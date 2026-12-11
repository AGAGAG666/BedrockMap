#include "controller/mcstructuresession.h"

#include <memory>
#include <utility>

#include "base/appcontext.h"
#include "controller/mcstructurevolumesource.h"
#include "io/documentio.h"

McstructureSession::McstructureSession(const QUrl& url, QString title, AppContext& context, QObject* parent)
    : WorkspaceSession(QStringLiteral("mcstructure"), io::DocumentIo::identifier(url), std::move(title), parent),
      url_(url),
      controller_(new BlockVolumeController(std::make_unique<McstructureVolumeSource>(context.resources()), context, this)) {
    document_.setParent(this);
    document_.setClipboard(&context.binaryClipboard());
    document_.setReadOnly(true);
    connect(controller_, &BlockVolumeController::voxelChanged, this, [this] {
        const auto volume = controller_->volume();
        document_.loadSharedMemory(volume ? volume->documentRoot : nullptr, this->title());
    });
}

void McstructureSession::open() { controller_->load(url_); }
