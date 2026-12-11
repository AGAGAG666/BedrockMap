#include "loader/chunkregion.h"

#include <QString>
#include <algorithm>
#include <bitset>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "base/config.h"
#include "base/resourcemanager.h"
#include "bedrock_key.h"
#include "color.h"
#include "data_3d.h"
#include "loader/asynclevelloader.h"
#include "palette.h"
#include "render/rendertimings.h"
#include "render/terraintiles.h"
#include "sub_chunk.h"

namespace {
    void readTerrainColumn(ChunkRegion& region, bl::chunk& chunk, const MapFilter& filter, int rw, int rh, int chx, int chz, int y,
                           int y_solid, const ResourceManager* resources) {
        const int x = (rw << 4) + chx;
        const int z = (rh << 4) + chz;
        const auto raw_info = chunk.get_block_with_color(chx, y, chz);
        const auto biome = chunk.get_biome(chx, y, chz);
        auto solid_info = raw_info;
        int16_t solid_height = static_cast<int16_t>(y);
        if (y_solid >= 0 && y_solid < y) {
            solid_info = chunk.get_block_with_color(chx, y_solid, chz);
            solid_height = static_cast<int16_t>(y_solid);
        }

        const bool transparent_water_overlay =
            setting::current().transparentWater && bl::is_water_block(raw_info.name) && y_solid >= 0 && y_solid < y;
        const auto& render_info = transparent_water_overlay ? solid_info : raw_info;
        const auto addonColor = resources ? resources->addonBlockColor(render_info.name) : std::nullopt;

        auto& tips = region.tips_info_[x][z];
        tips.block_id = region.internBlockName(render_info.name);
        tips.biome = chunk.get_top_biome(chx, chz);
        tips.height = static_cast<int16_t>(y);
        tips.solid_height = solid_height;
        tips.gpu_base_color = addonColor ? addonColor->rgba()
                                         : qRgba(render_info.color.r, render_info.color.g, render_info.color.b, render_info.color.a);
        tips.gpu_tint_kind = addonColor ? 0 : static_cast<uint8_t>(bl::block_biome_tint_kind(render_info.name));
        tips.gpu_water_overlay = transparent_water_overlay;
        tips.gpu_biome_visible = (filter.biomes_list_.count(biome) == 0) == filter.biome_black_mode_;
    }

    void readChunkCaves(bl::chunk& chunk, const MapFilter& filter, int rw, int rh, ChunkRegion& region, int min_y, int max_y, const ResourceManager* resources) {
        for (int x = 0; x < 16; ++x) {
            for (int z = 0; z < 16; ++z) {
                const auto [top_y, solid_y] = chunk.get_top_y(x, z, max_y);
                const int surface_y = std::max(top_y, solid_y);
                if (surface_y <= min_y) continue;

                int air_run = 0;
                int solid_run = 0;
                int solid_burden = 0;
                bool ceiling_has_leaves = false;

                // Select the highest two-block-high space below the surface with sufficient cover.
                for (int y = surface_y; y > min_y; --y) {
                    const auto& current = chunk.get_block_name(x, y, z);
                    if (bl::is_air_block_name(current) || (current == "minecraft:unknown" && !chunk.get_block_raw(x, y, z))) {
                        ++air_run;
                        solid_run = 0;
                    } else if (current != "minecraft:unknown") {
                        if (solid_run == 0) ceiling_has_leaves = bl::is_leaves_block(current);
                        ++solid_run;
                        if (!bl::is_water_block(current)) ++solid_burden;
                        air_run = 0;
                    }

                    if (air_run < 2) continue;

                    const auto& floor = chunk.get_block_name(x, y - 1, z);
                    if (bl::is_air_block_name(floor) || floor == "minecraft:unknown") continue;
                    if (solid_burden < 3 || ceiling_has_leaves) continue;

                    if ((filter.blocks_list_.count(floor) == 0) == filter.block_black_mode_)
                        readTerrainColumn(region, chunk, filter, rw, rh, x, z, y - 1, y - 1, resources);
                    break;
                }
            }
        }
    }

    void readChunkTerrain(bl::chunk& chunk, const MapFilter& filter, int rw, int rh, ChunkRegion& region, const ResourceManager* resources) {
        auto [min_y, max_y] = chunk.get_y_range();

        if (filter.cave_mode_) {
            readChunkCaves(chunk, filter, rw, rh, region, min_y, max_y, resources);
            return;
        }

        if (filter.enable_layer_) {
            if (filter.layer > max_y || filter.layer < min_y) return;
            for (int x = 0; x < 16; ++x) {
                for (int z = 0; z < 16; ++z) {
                    const auto& block = chunk.get_block_name(x, filter.layer, z);
                    if ((filter.blocks_list_.count(block) == 0) == filter.block_black_mode_)
                        readTerrainColumn(region, chunk, filter, rw, rh, x, z, filter.layer, -1, resources);
                }
            }
            return;
        }

        if (filter.isBlockFilterDefault()) {
            for (int x = 0; x < 16; ++x) {
                for (int z = 0; z < 16; ++z) {
                    auto [top_y, solid_y] = chunk.get_top_y(x, z, max_y);
                    if (top_y >= min_y) readTerrainColumn(region, chunk, filter, rw, rh, x, z, top_y, solid_y, resources);
                }
            }
            return;
        }

        for (int x = 0; x < 16; ++x) {
            for (int z = 0; z < 16; ++z) {
                int y = chunk.get_height(x, z);
                if (y < min_y) continue;
                bool found = false;
                int found_y = min_y - 1;
                int solid_y = min_y - 1;
                while (y >= min_y) {
                    const auto& block = chunk.get_block_name(x, y, z);
                    if (!found && (filter.blocks_list_.count(block) == 0) == filter.block_black_mode_) {
                        found = true;
                        found_y = y;
                        if (!bl::is_water_block(block)) {
                            solid_y = y;
                            break;
                        }
                        --y;
                        continue;
                    }
                    if (found && !bl::is_air_block_name(block) && !bl::is_water_block(block)) {
                        solid_y = y;
                        break;
                    }
                    --y;
                }
                if (found) readTerrainColumn(region, chunk, filter, rw, rh, x, z, found_y, solid_y, resources);
            }
        }
    }

    void readChunkActors(bl::chunk& chunk, const MapFilter& filter, ChunkRegion& region, const ResourceManager* resources) {
        auto entities = chunk.entities();
        const auto mode = setting::current().actorRenderStyle;
        for (auto& entity : entities) {
            const auto identifier = entity->identifier();
            auto key = QString::fromUtf8(identifier.data(), static_cast<qsizetype>(identifier.size())).replace("minecraft:", "");
            if ((filter.actors_list_.count(key.toStdString()) == 0) == filter.actor_black_mode_) {
                const QImage* icon = resources ? resources->actorImage(key) : nullptr;
                if (mode == 0) {
                    region.actors_[icon].push_back(entity->pos());
                } else {
                    auto& count = region.actors_counts_[chunk.get_pos()][icon];
                    count = {entity->pos(), count.count + 1};
                }
            }
        }
    }
}  // namespace

void RegionTimer::push(int64_t value) {
    this->values.push_back(value);
    if (this->values.size() > 20) {
        this->values.pop_front();
    }
}

ChunkRegion::~ChunkRegion() = default;

int ChunkRegion::internBlockName(const std::string& name) {
    const int gid = bl::block_name_to_runtime_id(name);
    if (gid >= 0) return gid;
    auto it = this->local_block_ids_.find(name);
    if (it != this->local_block_ids_.end()) return it->second;
    this->local_block_names_.push_back(name);
    const int lid = -static_cast<int>(this->local_block_names_.size());
    this->local_block_ids_.emplace(name, lid);
    return lid;
}

std::string ChunkRegion::blockName(int id) const {
    if (id >= 0) return bl::block_runtime_id_to_full_name(id);
    const int idx = -id - 1;
    if (idx >= 0 && idx < static_cast<int>(this->local_block_names_.size())) {
        return this->local_block_names_[idx];
    }
    return std::string();
}

void LoadRegionTask::run() {
    auto begin = std::chrono::steady_clock::now();
    const auto timings = loader_ ? loader_->timings() : std::shared_ptr<RenderTimings>{};
    const RenderTimingScope region_scope(timings.get(), QStringLiteral("Region bake"));

    auto* region = new ChunkRegion();
    region->resourceSnapshot = resources_ ? resources_->snapshot() : nullptr;
    const auto* resources = region->resourceSnapshot.get();
    bl::chunk* chunks_[constant::RW * constant::RW]{nullptr};
    {
        const RenderTimingScope scope(timings.get(), QStringLiteral("Chunk load"));
        for (int i = 0; i < constant::RW; i++) {
            for (int j = 0; j < constant::RW; j++) {
                bl::chunk_pos p{this->pos_.x + i, this->pos_.z + j, this->pos_.dim};
                if (this->loader_->chunkPresence(p) == AsyncLevelLoader::ChunkPresence::Absent) continue;
                chunks_[i * constant::RW + j] =
                    this->loader_->getChunk(p, bl::chunk_load_policy::Terrain | bl::chunk_load_policy::Actor | bl::chunk_load_policy::Others);
            }
        }
    }

    auto load_end = std::chrono::steady_clock::now();

    for (auto& chunk : chunks_) {
        if (chunk && chunk->loaded()) {
            region->valid = true;
            break;
        }
    }

    int chunk_count = 0;

    if (region->valid) {
        for (int rw = 0; rw < constant::RW; rw++) {
            for (int rh = 0; rh < constant::RW; rh++) {
                auto* chunk = chunks_[rw * constant::RW + rh];
                region->chunk_bit_map_.set(rw * constant::RW + rh, chunk != nullptr);
            }
        }

        {
            const RenderTimingScope scope(timings.get(), QStringLiteral("Read terrain data"));
            for (int rw = 0; rw < constant::RW; rw++) {
                for (int rh = 0; rh < constant::RW; rh++) {
                    auto* chunk = chunks_[rw * constant::RW + rh];
                    if (!chunk) continue;
                    chunk_count++;
                    readChunkTerrain(*chunk, this->filter_, rw, rh, *region, resources);
                }
            }
        }

        {
            const RenderTimingScope scope(timings.get(), QStringLiteral("Read actor data"));
            for (int rw = 0; rw < constant::RW; rw++) {
                for (int rh = 0; rh < constant::RW; rh++) {
                    auto* chunk = chunks_[rw * constant::RW + rh];
                    if (!chunk) continue;
                    readChunkActors(*chunk, this->filter_, *region, resources);
                    auto& hss = chunk->HSAs();
                    region->HSAs_.insert(region->HSAs_.end(), hss.begin(), hss.end());
                }
            }
        }
    }

    TerrainTileSnapshot tile;
    if (tile_request_.enabled && region->valid) {
        tile = TerrainTiles::buildSnapshot(*region, this->pos_, tile_request_.blocks_per_texel, tile_request_.layer);
    }

    auto total_end = std::chrono::steady_clock::now();
    auto load_time = std::chrono::duration_cast<std::chrono::microseconds>(load_end - begin).count();
    auto render_time = std::chrono::duration_cast<std::chrono::microseconds>(total_end - load_end).count();
    if (chunk_count > 0) {
        load_time /= chunk_count;
        render_time /= chunk_count;
    }
    RegionRenderResult result;
    result.pos = pos_;
    result.region = std::shared_ptr<ChunkRegion>(region);
    result.load_time = load_time;
    result.render_time = render_time;
    result.tile = std::move(tile);
    emit finish(std::move(result));
    for (auto* chunk : chunks_) delete chunk;
}

int64_t RegionTimer::mean() const {
    return this->values.empty() ? 0 : std::accumulate(values.begin(), values.end(), 0ll) / static_cast<int64_t>(values.size());
}
