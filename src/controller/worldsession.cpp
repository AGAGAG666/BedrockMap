#include "controller/worldsession.h"

#include <QtConcurrent>
#include <QDebug>
#include <algorithm>

#include "base/appcontext.h"
#include "base/addonresources.h"
#include "base/resourcemanager.h"
#include "base/config.h"
#include "base/platform.h"
#include "base/worldenv.h"
#include "controller/worldvolumesource.h"
#include "loader/asynclevelloader.h"
#include "loader/leveldbxor.h"
#include "nbt.h"

WorldSession::WorldSession(QString path, QString title, AppContext& context, QObject* parent)
    : WorkspaceSession(QStringLiteral("world"), platform::normalizeLocalPath(path),
                       title.isEmpty() ? QStringLiteral("World workspace") : std::move(title), parent),
      context_(context),
      world_resources_(std::make_unique<ResourceManager>(&context.resources())),
      map_view_state_(this),
      map_controller_(&map_view_state_, context, this),
      chunk_editor_(this),
      voxel_view_(std::make_unique<WorldVolumeSource>(), context, this),
      global_data_(context, this),
      world_entities_(this) {
    connect(&open_watcher_, &QFutureWatcher<OpenResult>::finished, this, &WorldSession::onOpenFinished);
    connect(this, &WorldSession::canSaveChanged, this, &WorldSession::entityRegionDeletionChanged);
    connect(&world_entities_, &WorldEntityController::stateChanged, this, &WorldSession::entityRegionDeletionChanged);
    connect(&map_controller_, &MapController::operationChanged, this, &WorldSession::entityRegionDeletionChanged);
    connect(&chunk_editor_, &ChunkEditorController::dirtyChanged, this, &WorldSession::entityRegionDeletionChanged);
    connect(&chunk_editor_, &ChunkEditorController::loadingChanged, this, &WorldSession::entityRegionDeletionChanged);
    connect(&map_controller_, &MapController::operationFinished, this, [this] {
        if (closing_ || deleting_entity_region_ < 0) return;
        const int row = deleting_entity_region_;
        deleting_entity_region_ = -1;
        world_entities_.removeDeletedRegion(row, entity_delete_revision_);
        emit entityRegionDeletionChanged();
        emit canSaveChanged();
    });
    connect(&map_controller_, &MapController::operationFailed, this, [this](const QString& error) {
        if (closing_ || deleting_entity_region_ < 0) return;
        deleting_entity_region_ = -1;
        world_entities_.invalidate();
        world_entities_.setError(error);
        refreshDirty();
        emit entityRegionDeletionChanged();
        emit canSaveChanged();
    });
    connect(&save_watcher_, &QFutureWatcher<bool>::finished, this, &WorldSession::onSaveFinished);
    connect(&global_data_, &GlobalDataController::dirtyChanged, this, &WorldSession::refreshDirty);
    connect(&global_data_, &GlobalDataController::sectionsChanged, this, &WorldSession::titleBarActionsChanged);
    connect(&chunk_editor_, &ChunkEditorController::dirtyChanged, this, &WorldSession::refreshDirty);
    connect(this, &WorkspaceSession::savingChanged, this, &WorldSession::canSaveChanged);
    connect(this, &WorldSession::canSaveChanged, this, &WorkspaceSession::titleBarActionsChanged);
    connect(this, &WorldSession::workspaceSectionChanged, this, &WorkspaceSession::titleBarActionsChanged);
    connect(this, &WorkspaceSession::savingChanged, this, [this] { map_controller_.setEditingBlocked(closing_ || saving()); });
    connect(&map_controller_, &MapController::mapDataChanged, this, [this](const QRegion& region, int dimension) {
        if (terrain_data_) terrain_data_->invalidateRegions(region, dimension);
    });
    connect(&map_controller_, &MapController::mapFilterChanged, this, [this] {
        if (terrain_data_) terrain_data_->reload();
    });
    connect(&voxel_view_, &BlockVolumeController::regionsChanged, &map_controller_, &MapController::refreshRegions);
    const auto refreshVoxelEditingState = [this] {
        map_controller_.setEditingBlocked(closing_ || saving() || voxel_view_.deleting() || voxel_view_.importing() ||
                                          voxel_view_.importPreviewActive() || voxel_view_.copying());
        emit canSaveChanged();
    };
    connect(&voxel_view_, &VoxelSceneController::deletingChanged, this, refreshVoxelEditingState);
    connect(&voxel_view_, &BlockVolumeController::importingChanged, this, refreshVoxelEditingState);
    connect(&voxel_view_, &BlockVolumeController::importPreviewChanged, this, refreshVoxelEditingState);
    connect(&voxel_view_, &BlockVolumeController::copyingChanged, this, refreshVoxelEditingState);
    connect(&voxel_view_, &VoxelSceneController::loadingChanged, this, &WorldSession::canSaveChanged);
}

WorldSession::~WorldSession() { close(); }

bool WorldSession::canDeleteEntityRegion() const {
    return !closing_ && canSave() && !map_controller_.operationRunning() && !chunk_editor_.dirty() && !chunk_editor_.loading() &&
           world_entities_.loaded() && !world_entities_.loading() && !world_entities_.stale();
}

bool WorldSession::deleteEntityRegion(int row) {
    if (!canDeleteEntityRegion()) return false;
    const auto region = world_entities_.regionPosition(row);
    if (!region) return false;
    auto targets = world_entities_.regionTargets(row);
    if (targets.empty()) return false;
    if (chunk_editor_.hasChunk()) {
        const bl::chunk_pos edited(chunk_editor_.chunkX(), chunk_editor_.chunkZ(), chunk_editor_.dimension());
        if (std::any_of(targets.begin(), targets.end(), [&](const auto& target) { return target.sourceChunk == edited; }))
            chunk_editor_.clear();
    }
    deleting_entity_region_ = row;
    entity_delete_revision_ = world_entities_.revision();
    if (!map_controller_.deleteRegionEntitiesAsync(std::move(targets), *region)) {
        deleting_entity_region_ = -1;
        return false;
    }
    emit entityRegionDeletionChanged();
    emit canSaveChanged();
    return true;
}

QVariantList WorldSession::titleBarNavigationSections() const {
    QVariantList sections{QVariantMap{{QStringLiteral("title"), tr("World entities")},
        {QStringLiteral("iconName"), QStringLiteral("villager")}, {QStringLiteral("count"), 0},
        {QStringLiteral("dirty"), false}}};
    sections.append(global_data_.sections());
    return sections;
}

void WorldSession::setWorkspaceSection(int section) {
    if (section < 0 || workspace_section_ == section) return;
    workspace_section_ = section;
    emit workspaceSectionChanged();
}

void WorldSession::setWorkspaceRoute(const QString& route) {
    if (workspace_route_ == route) return;
    workspace_route_ = route;
    emit workspaceRouteChanged();
}

void WorldSession::setActive(bool active) {
    if (closing_ && active) return;
    if (this->active() == active) return;
    WorkspaceSession::setActive(active);
    if (terrain_data_) terrain_data_->setActive(active);
}

void WorldSession::ensureTerrainData() {
    if (terrain_data_) return;
    terrain_data_ = std::make_unique<TerrainDataProvider>(this);
    terrain_data_->setWorldEntities(&world_entities_);
    // The session may already be active when its renderer-independent provider
    // is created. In that case no later activeChanged signal will arrive.
    terrain_data_->setActive(active());
}

void WorldSession::refreshAddonResources() {
    if (!loader_ || !loader_->isOpen() || closing_) return;
    setIndexLoading(loader_->preloadAllChunkCoords());
    loader_->refreshResources();
    if (terrain_data_) terrain_data_->reload();
    world_entities_.invalidate();
    chunk_editor_.refreshResources();
    voxel_view_.refreshResources();
}

void WorldSession::open() {
    if (closing_) return;
    if (state_ == State::Running || state_ == State::Succeeded) return;
    if (path().isEmpty()) {
        setErrorCode(QStringLiteral("path-unavailable"));
        setState(State::Failed);
        return;
    }
    setErrorCode({});
    setProgress(0);
    setIndexProgress(0, 0);
    setIndexLoading(setting::current().preloadAllChunkCoords);
    setState(State::Running);
    qInfo("[WorldOpen] Creating level loader");
    opening_loader_ = std::make_unique<AsyncLevelLoader>(world_resources_.get());
    opening_loader_->setPreloadAllChunkCoords(setting::current().preloadAllChunkCoords);
    opening_loader_->setChunkOverviewEnabled(setting::current().chunkOverviewEnabled);
    connect(opening_loader_.get(), &AsyncLevelLoader::chunkCoordsPreloadProgress, this,
            [this](qulonglong scannedKeys, qulonglong chunks) { setIndexProgress(scannedKeys, chunks); });
    connect(opening_loader_.get(), &AsyncLevelLoader::chunkCoordsPreloadFinished, this, [this] {
        setIndexProgress(scanned_keys_, indexed_chunks_);
        setProgress(100);
        setIndexLoading(false);
    });
    auto* loader = opening_loader_.get();
    const auto native_path = path().toStdString();
    const auto mode = setting::current().leveldbXorMode;
    const auto configured_key = setting::current().leveldbXorKey.toStdString();
    open_watcher_.setFuture(QtConcurrent::run([loader, resources = world_resources_.get(), native_path, mode, configured_key] {
        qInfo("[WorldOpen] Loading add-on resources");
        const auto catalog = AddonResources::load({}, QString::fromStdString(native_path));
        for (const auto& warning : catalog->warnings) qWarning().noquote() << warning;
        if (!catalog->error.isEmpty()) qWarning().noquote() << catalog->error;
        resources->setAddonResources(catalog);
        qInfo("[WorldOpen] Preparing LevelDB environment");
        auto env = std::make_shared<platform::WorldEnv>();
        const bool useConfiguredKey = mode != 0 && (mode == 1 || leveldb_xor::isEncrypted(QString::fromStdString(native_path)));
        const auto key = useConfiguredKey ? configured_key : std::string{};
        qInfo("[WorldOpen] Opening world storage");
        if (loader->open(native_path, key, env)) return OpenResult::Opened;
        return env->writeAccessDenied() ? OpenResult::WriteAccessDenied : OpenResult::Failed;
    }));
}

void WorldSession::close() {
    if (closing_) return;
    closing_ = true;
    map_controller_.setEditingBlocked(true);
    setActive(false);
    // Unload QML pages before clearing any controller's data. Watcher results
    // queued before close must never publish into this session again.
    if (state_ != State::Idle) setState(State::Cancelled);
    if (open_watcher_.isRunning()) open_watcher_.waitForFinished();
    if (save_watcher_.isRunning()) save_watcher_.waitForFinished();
    map_controller_.waitForOperation();
    global_data_.stopAndWait();
    deleting_entity_region_ = -1;
    world_entities_.setLoader(nullptr);
    chunk_editor_.setLoader(nullptr);
    voxel_view_.setLoader(nullptr);
    if (loader_) {
        map_controller_.setLevelLoader(nullptr);
        if (terrain_data_) terrain_data_->setLoader(nullptr);
        loader_->close();
        loader_.reset();
    }
    if (opening_loader_) {
        opening_loader_->close();
        opening_loader_.reset();
    }
    emit closed();
}

void WorldSession::onOpenFinished() {
    if (closing_) return;
    qInfo("[WorldOpen] Applying storage open result");
    if (open_watcher_.result() != OpenResult::Opened) {
        opening_loader_.reset();
        setErrorCode(open_watcher_.result() == OpenResult::WriteAccessDenied ? QStringLiteral("world-write-denied")
                                                                             : QStringLiteral("database-open-failed"));
        setState(State::Failed);
        return;
    }
    loader_ = std::move(opening_loader_);
    world_entities_.setLoader(loader_.get());
    chunk_editor_.setLoader(loader_.get());
    voxel_view_.setLoader(loader_.get());
    if (terrain_data_) terrain_data_->setLoader(loader_.get());
    // Install the terrain provider first. MapController emits worldStateChanged
    // when its loader is attached, which is the signal used by QML terrain
    // items to issue their initial viewport requests.
    map_controller_.setLevelLoader(loader_.get());
    connect(loader_.get(), &AsyncLevelLoader::dirtyChanged, this, &WorldSession::refreshDirty);
    if (setting::current().loadGlobalData) {
        auto* level_root = loader_->level().dat().root();
        global_data_.start(loader_.get(), level_root);
    }
    if (!loader_->preloadAllChunkCoords()) {
        setIndexLoading(false);
    }
    setProgress(100);
    qInfo("[WorldOpen] Activating ready world");
    setState(State::Succeeded);
    emit opened();
    qInfo("[WorldOpen] World opened");
}

bool WorldSession::commit() {
    if (closing_ || saving() || !loader_ || !loader_->isOpen() || map_controller_.operationRunning() || voxel_view_.loading() ||
        voxel_view_.deleting() || voxel_view_.importing() || voxel_view_.importPreviewActive() || voxel_view_.copying())
        return false;

    if (chunk_editor_.dirty()) {
        emit saveFailed(tr("Save chunk editor changes before saving the world."));
        refreshDirty();
        return true;
    }
    QString global_error;
    pending_global_modifies_ = global_data_.collectLevelDbChanges(&global_error);
    if (!global_error.isEmpty()) {
        emit saveFailed(global_error);
        refreshDirty();
        return true;
    }
    pending_level_dat_ = global_data_.levelDatSnapshot();
    if (!loader_->isDirty() && pending_global_modifies_.empty() && !pending_level_dat_) {
        refreshDirty();
        return true;
    }

    setSaving(true);
    auto* loader = loader_.get();
    const auto global_modifies = pending_global_modifies_;
    auto* level_dat = pending_level_dat_.get();
    save_watcher_.setFuture(
        QtConcurrent::run([loader, global_modifies, level_dat] { return loader->commitEdits(global_modifies, level_dat); }));
    return true;
}

void WorldSession::onSaveFinished() {
    if (closing_) return;
    const bool success = save_watcher_.result();
    setSaving(false);

    if (success) {
        global_data_.markSaved();
        pending_level_dat_.reset();
        pending_global_modifies_.clear();
        refreshDirty();
        emit saved();
        return;
    }

    pending_level_dat_.reset();
    pending_global_modifies_.clear();
    refreshDirty();
    emit saveFailed(tr("Saving the world failed."));
}

void WorldSession::refreshDirty() {
    if (closing_) return;
    const bool dirty = (loader_ && loader_->isDirty()) || global_data_.isDirty() || chunk_editor_.dirty();
    setDirty(dirty);
}

void WorldSession::setState(State state) {
    if (state_ == state) return;
    state_ = state;
    emit stateChanged();
    emit readyChanged();
    emit canSaveChanged();
}

void WorldSession::setProgress(int progress) {
    progress = qBound(0, progress, 100);
    if (progress_ == progress) return;
    progress_ = progress;
    emit progressChanged();
}

void WorldSession::setIndexLoading(bool loading) {
    if (index_loading_ == loading) return;
    index_loading_ = loading;
    emit indexLoadingChanged();
    emit readyChanged();
    emit canSaveChanged();
}

void WorldSession::setIndexProgress(qulonglong scannedKeys, qulonglong chunks) {
    if (scanned_keys_ == scannedKeys && indexed_chunks_ == chunks) return;
    scanned_keys_ = scannedKeys;
    indexed_chunks_ = chunks;
    emit indexProgressChanged();
}

void WorldSession::setErrorCode(const QString& code) {
    if (error_code_ == code) return;
    error_code_ = code;
    emit errorCodeChanged();
}
