#include "dock.hpp"
#include "engine.hpp"
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDockWidget>
#include <QDragEnterEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMainWindow>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QSlider>
#include <QSpinBox>
#include <QStackedWidget>
#include <QVBoxLayout>
#include <obs-frontend-api.h>
#include <util/platform.h>

namespace tl {

constexpr int64_t NONE = INT64_MIN;
constexpr double GRAB = 7; // how close to a block edge counts as on it

static QString clock(int64_t ns)
{
	const int64_t s = (ns + SEC / 2) / SEC;
	return QString("%1:%2").arg(s / 60).arg(s % 60, 2, 10, QChar('0'));
}

QColor TimelineView::colour(int track)
{
	static const QColor c[] = {QColor("#e07a5f"), QColor("#3d9970"), QColor("#4a7fd6"), QColor("#c79a2e"),
				   QColor("#9b6bc9"), QColor("#2a9d9d"), QColor("#c75c8f"), QColor("#7a8450")};
	return c[size_t(std::max(track, 0)) % std::size(c)];
}

TimelineView::TimelineView(QWidget *parent) : QWidget(parent)
{
	setMouseTracking(true);
	setAcceptDrops(true);
	setObjectName("timelineView");
}

void TimelineView::setBrush(int track)
{
	brush_ = track;
	paintFrom_ = NONE;
	emit brushChanged(track);
	update();
}

QRectF TimelineView::lane() const
{
	return QRectF(8, 34, width() - 16, std::max(30, height() - 34 - 60));
}

QRectF TimelineView::audioRow() const
{
	const QRectF r = lane();
	return QRectF(r.left(), r.bottom() + 6, r.width(), 48);
}

QRectF TimelineView::clipRect(const ClipInfo &c, const Window &w) const
{
	const QRectF r = audioRow();
	const double a = xOf(c.start, w), b = xOf(c.start + c.length, w);
	return QRectF(a, r.top() + 2, std::max(8.0, b - a), 24);
}

int TimelineView::clipAt(const QPointF &p, const Window &w) const
{
	int hit = -1; // the last one is drawn on top
	for (auto &c : Engine::get().clips().list())
		if (clipRect(c, w).contains(p))
			hit = c.id;
	return hit;
}

TimelineView::Window TimelineView::window() const
{
	const Engine &e = Engine::get();
	return {e.playhead(), e.playhead() + e.delay()};
}

double TimelineView::xOf(int64_t t, const Window &w) const
{
	const QRectF r = lane();
	return r.left() + r.width() * double(t - w.start) / double(w.end - w.start);
}

int64_t TimelineView::timeAt(double x, const Window &w) const
{
	const QRectF r = lane();
	return w.start + int64_t(std::clamp((x - r.left()) / r.width(), 0.0, 1.0) * double(w.end - w.start));
}

int64_t TimelineView::cutNear(double x, const Window &w) const
{
	int64_t best = NONE;
	double dist = GRAB;
	const auto blocks = Engine::get().edl().blocks(w.start, w.end);
	for (size_t i = 1; i < blocks.size(); i++) {
		const double d = std::abs(xOf(blocks[i].start, w) - x);
		if (d < dist) {
			dist = d;
			best = blocks[i].start;
		}
	}
	return best;
}

void TimelineView::paintEvent(QPaintEvent *)
{
	Engine &e = Engine::get();
	QPainter p(this);
	p.setRenderHint(QPainter::Antialiasing);
	if (!e.running())
		return;
	const Window w = window();
	const QRectF r = lane();
	const QColor ink = palette().color(QPalette::WindowText);
	QColor quiet = ink;
	quiet.setAlphaF(0.6f);
	const auto tracks = e.tracks();
	auto name = [&](int id) {
		for (auto &t : tracks)
			if (t.id == id)
				return QString::fromStdString(t.name);
		return QString();
	};

	auto drawBlock = [&](double x0, double x1, int track, bool fade, double opacity) {
		QRectF b(x0, r.top(), std::max(1.0, x1 - x0), r.height());
		QColor c = colour(track);
		p.setPen(QPen(c, 1.5));
		c.setAlphaF(float(opacity));
		p.setBrush(c);
		p.drawRoundedRect(b.adjusted(1, 0, -1, 0), 4, 4);
		p.setPen(ink);
		if (b.width() > 24)
			p.drawText(b.adjusted(8, 0, -8, 0), Qt::AlignVCenter | Qt::AlignLeft,
				   p.fontMetrics().elidedText(name(track), Qt::ElideRight, int(b.width()) - 16));
		if (fade) {
			p.setPen(QPen(ink, 1.5));
			p.drawLine(QPointF(x0 - 6, r.top()), QPointF(x0 + 6, r.bottom()));
			p.drawLine(QPointF(x0 + 6, r.top()), QPointF(x0 - 6, r.bottom()));
		}
	};
	p.save();
	p.setClipRect(r.adjusted(-2, -2, 2, 2));
	const int64_t recorded = w.start + e.untilOnAir(); // before this there is nothing
	for (auto &b : e.edl().blocks(w.start, w.end))
		if (b.end > recorded)
			drawBlock(xOf(std::max(b.start, recorded), w), xOf(b.end, w), b.track, b.fade && b.start > recorded, 0.45);
	if (paintFrom_ != NONE && brush_ >= 0 && mouseX_ >= 0) {
		const double a = xOf(paintFrom_, w);
		drawBlock(std::min(a, mouseX_), std::max(a, mouseX_), brush_, false, 0.8);
	}
	// Too late to change: shaded.
	QColor shade = palette().color(QPalette::Window);
	shade.setAlphaF(0.55f);
	p.fillRect(QRectF(r.left(), r.top(), xOf(e.lockedUntil(), w) - r.left(), r.height()), shade);
	p.restore();

	// Audio: dropped files at their moment, the looping song underneath.
	const QRectF m = audioRow();
	const QColor green("#2f9e6e");
	p.setPen(QPen(dropX_ >= 0 ? green : quiet, dropX_ >= 0 ? 2 : 1));
	p.setBrush(Qt::NoBrush);
	p.drawRoundedRect(m, 4, 4);
	const auto clips = e.clips().list();
	p.setPen(quiet);
	if (clips.empty())
		p.drawText(QRectF(m.left() + 8, m.top() + 2, m.width() - 16, 24), Qt::AlignVCenter | Qt::AlignLeft,
			   tr("Drop songs and sounds here"));
	p.setPen(musicName.isEmpty() ? quiet : ink);
	p.drawText(QRectF(m.left() + 8, m.top() + 26, m.width() - 16, 20), Qt::AlignVCenter | Qt::AlignLeft,
		   musicName.isEmpty() ? tr("No looping song")
				       : QString::fromUtf8("\xE2\x99\xAA ") + musicName + tr(" (loops)"));
	p.save();
	p.setClipRect(m);
	for (auto &c : clips) {
		const QRectF b = clipRect(c, w);
		QColor fill = green;
		p.setPen(QPen(fill, 1.5));
		fill.setAlphaF(c.id == clip_ ? 0.8f : 0.5f);
		p.setBrush(fill);
		p.drawRoundedRect(b, 4, 4);
		const QRectF text = b.intersected(m).adjusted(6, 0, -6, 0);
		p.setPen(ink);
		if (text.width() > 16)
			p.drawText(text, Qt::AlignVCenter | Qt::AlignLeft,
				   p.fontMetrics().elidedText(QFileInfo(QString::fromStdString(c.path)).completeBaseName(),
							      Qt::ElideRight, int(text.width())));
	}
	if (dropX_ >= 0) {
		p.setPen(QPen(green, 2));
		p.drawLine(QPointF(dropX_, m.top()), QPointF(dropX_, m.bottom()));
	}
	p.restore();

	// Edges and labels.
	p.setPen(QPen(QColor("#d83a34"), 2));
	p.drawLine(QPointF(r.left(), 20), QPointF(r.left(), m.bottom()));
	p.setPen(QPen(ink, 1.5, Qt::DashLine));
	p.drawLine(QPointF(r.right(), 20), QPointF(r.right(), m.bottom()));
	p.setPen(ink);
	const QRectF top(r.left(), 0, r.width(), 18);
	p.drawText(top, Qt::AlignLeft | Qt::AlignVCenter, tr("Going out now"));
	p.drawText(top, Qt::AlignRight | Qt::AlignVCenter, tr("Happening now"));

	// Ticks: how long until that moment goes out.
	const int64_t steps[] = {SEC, 5 * SEC, 10 * SEC, 15 * SEC, 30 * SEC, 60 * SEC};
	int64_t step = steps[5];
	for (int64_t s : steps)
		if (r.width() * double(s) / double(e.delay()) > 55) {
			step = s;
			break;
		}
	p.setPen(quiet);
	for (int64_t t = step; t < e.delay(); t += step) {
		const double x = xOf(w.start + t, w);
		if (x < r.left() + 110 || x > r.right() - 130)
			continue;
		p.drawLine(QPointF(x, r.top() - 5), QPointF(x, r.top() - 1));
		p.drawText(QRectF(x - 25, 8, 50, 18), Qt::AlignCenter, clock(t));
	}
	if (mouseX_ >= r.left() && mouseX_ <= r.right()) {
		p.setPen(QPen(ink, 1, Qt::DotLine));
		p.drawLine(QPointF(mouseX_, r.top()), QPointF(mouseX_, r.bottom()));
	}
}

void TimelineView::mousePressEvent(QMouseEvent *ev)
{
	if (ev->button() != Qt::LeftButton || !Engine::get().running())
		return;
	const Window w = window();
	const double x = ev->position().x();
	if (ev->position().y() > lane().bottom() + 2) {
		const int64_t t = timeAt(x, w);
		for (auto &c : Engine::get().clips().list())
			if (c.id == clipAt(ev->position(), w)) {
				if (c.playing) {
					emit refused(tr("That sound is already playing. Right-click it to stop it."));
					return;
				}
				clip_ = c.id;
				clipGrab_ = t - c.start;
			}
		return;
	}
	const int64_t cut = cutNear(x, w);
	if (cut != NONE)
		dragging_ = cut;
	else if (brush_ >= 0)
		paintFrom_ = timeAt(x, w);
	else
		emit refused(tr("Pick a scene above first, then drag across the part it should cover."));
}

void TimelineView::mouseMoveEvent(QMouseEvent *ev)
{
	mouseX_ = ev->position().x();
	if (!Engine::get().running())
		return;
	Engine &e = Engine::get();
	const Window w = window();
	if (dragging_ != NONE) {
		const int64_t to = timeAt(mouseX_, w);
		if (e.edl().moveCut(dragging_, to, e.lockedUntil()))
			dragging_ = to;
	}
	if (clip_ >= 0)
		e.clips().move(clip_, std::max(timeAt(mouseX_, w) - clipGrab_, e.lockedUntil() + 50 * MS),
			       e.lockedUntil());
	const bool onAudio = ev->position().y() > lane().bottom() + 2;
	setCursor(onAudio ? (clipAt(ev->position(), w) >= 0 ? Qt::SizeAllCursor : Qt::ArrowCursor)
		  : dragging_ != NONE || cutNear(mouseX_, w) != NONE ? Qt::SizeHorCursor
		  : brush_ >= 0                                    ? Qt::CrossCursor
								   : Qt::ArrowCursor);
	update();
}

void TimelineView::mouseReleaseEvent(QMouseEvent *ev)
{
	if (ev->button() != Qt::LeftButton)
		return;
	const int64_t from = paintFrom_;
	const bool wasDragging = dragging_ != NONE;
	dragging_ = paintFrom_ = NONE;
	clip_ = -1;
	Engine &e = Engine::get();
	if (wasDragging || from == NONE || !e.running())
		return;
	const Window w = window();
	int64_t a = from, b = timeAt(ev->position().x(), w);
	if (a > b)
		std::swap(a, b);
	if (xOf(b, w) - xOf(a, w) < 4) {
		emit refused(tr("Drag across the timeline to say how long the scene should last."));
		return;
	}
	Cut c;
	c.track = brush_;
	c.transition = duration > 0 ? transition : "";
	c.duration = c.transition.empty() ? 0 : duration;
	// Dragged into the part that is already going out: start as early as allowed.
	a = std::max(a, e.lockedUntil() + c.duration / 2 + 50 * MS);
	if (b <= a || !e.edl().setRange(a, b, c, e.lockedUntil()))
		emit refused(tr("Too late to change that part, it is already going out."));
	update();
}

void TimelineView::contextMenuEvent(QContextMenuEvent *ev)
{
	Engine &e = Engine::get();
	if (!e.running())
		return;
	QMenu menu(this);
	if (ev->pos().y() > lane().bottom() + 2) {
		const int id = clipAt(ev->pos(), window());
		QAction *gone = menu.addAction(tr("Remove this sound"));
		gone->setEnabled(id >= 0);
		if (menu.exec(ev->globalPos()) == gone)
			e.clips().remove(id);
		update();
		return;
	}
	const int64_t cut = cutNear(ev->pos().x(), window());
	QAction *remove = menu.addAction(tr("Remove this cut"));
	remove->setEnabled(cut != NONE);
	if (menu.exec(ev->globalPos()) == remove && !e.edl().removeCut(cut, e.lockedUntil()))
		emit refused(tr("Too late to remove that cut, it is already going out."));
	update();
}

void TimelineView::dragEnterEvent(QDragEnterEvent *ev)
{
	if (Engine::get().running() && ev->mimeData()->hasUrls())
		ev->acceptProposedAction();
}

void TimelineView::dragMoveEvent(QDragMoveEvent *ev)
{
	dropX_ = ev->position().x();
	ev->acceptProposedAction();
}

void TimelineView::dragLeaveEvent(QDragLeaveEvent *)
{
	dropX_ = -1;
}

// Several files dropped together play one after the other.
void TimelineView::dropEvent(QDropEvent *ev)
{
	dropX_ = -1;
	Engine &e = Engine::get();
	if (!e.running())
		return;
	int64_t t = std::max(timeAt(ev->position().x(), window()), e.lockedUntil() + SEC);
	for (const QUrl &url : ev->mimeData()->urls()) {
		const QString path = url.toLocalFile();
		if (path.isEmpty() || !e.addClip(path.toStdString(), t)) {
			emit refused(tr("OBS can't play \"%1\" as sound.").arg(url.fileName()));
			continue;
		}
		t += e.clips().list().back().length;
	}
	ev->acceptProposedAction();
}

void TimelineView::leaveEvent(QEvent *)
{
	mouseX_ = -1;
	update();
}

// ---------------------------------------------------------------------------

Dock::Dock(QWidget *parent) : QWidget(parent)
{
	setAcceptDrops(true);
	auto *outer = new QVBoxLayout(this);
	outer->setContentsMargins(6, 6, 6, 6);
	pages_ = new QStackedWidget(this);
	status_ = new QLabel(this);
	status_->setObjectName("timelineStatus");
	status_->setWordWrap(true);
	outer->addWidget(pages_, 1);
	outer->addWidget(status_);

	// Before starting: choose scenes and delay.
	auto *setup = new QWidget;
	auto *s = new QHBoxLayout(setup);
	auto *left = new QVBoxLayout;
	left->addWidget(new QLabel(tr("Scenes to record. The top one ticked shows wherever you don't edit; "
				      "drag to reorder.")));
	scenes_ = new QListWidget;
	scenes_->setObjectName("timelineScenes");
	scenes_->setDragDropMode(QAbstractItemView::InternalMove);
	left->addWidget(scenes_, 1);
	s->addLayout(left, 1);
	auto *right = new QVBoxLayout;
	auto *delayRow = new QHBoxLayout;
	delayRow->addWidget(new QLabel(tr("Delay")));
	delay_ = new QSpinBox;
	delay_->setObjectName("timelineDelay");
	delay_->setRange(10, 600);
	delay_->setSingleStep(30);
	delay_->setValue(180);
	delay_->setSuffix(tr(" s"));
	delayRow->addWidget(delay_);
	right->addLayout(delayRow);
	start_ = new QPushButton(tr("Start timeline"));
	start_->setObjectName("timelineStart");
	right->addWidget(start_);
	right->addStretch(1);
	s->addLayout(right);
	pages_->addWidget(setup);

	// While running: tools on top, timeline below.
	auto *run = new QWidget;
	auto *v = new QVBoxLayout(run);
	v->setContentsMargins(0, 0, 0, 0);
	auto *tools = new QHBoxLayout;
	sceneButtons_ = new QHBoxLayout;
	tools->addLayout(sceneButtons_);
	tools->addSpacing(12);
	transitions_ = new QComboBox;
	transitions_->setObjectName("timelineTransition");
	transitions_->setToolTip(tr("How new cuts switch between scenes"));
	tools->addWidget(transitions_);
	fadeMs_ = new QSpinBox;
	fadeMs_->setRange(100, 5000);
	fadeMs_->setSingleStep(100);
	fadeMs_->setValue(500);
	fadeMs_->setSuffix(tr(" ms"));
	tools->addWidget(fadeMs_);
	tools->addStretch(1);
	music_ = new QPushButton(tr("Looping song..."));
	music_->setObjectName("timelineMusic");
	tools->addWidget(music_);
	volume_ = new QSlider(Qt::Horizontal);
	volume_->setRange(0, 100);
	volume_->setValue(50);
	volume_->setFixedWidth(90);
	volume_->setToolTip(tr("Volume of songs and sounds"));
	tools->addWidget(volume_);
	auto *stopButton = new QPushButton(tr("Stop"));
	stopButton->setObjectName("timelineStop");
	tools->addWidget(stopButton);
	v->addLayout(tools);
	view_ = new TimelineView;
	v->addWidget(view_, 1);
	pages_->addWidget(run);

	connect(start_, &QPushButton::clicked, this, &Dock::start);
	connect(stopButton, &QPushButton::clicked, this, &Dock::askStop);
	connect(scenes_, &QListWidget::itemChanged, this, &Dock::rememberTicks);
	connect(scenes_->model(), &QAbstractItemModel::rowsMoved, this, &Dock::rememberTicks);
	connect(view_, &TimelineView::refused, this, &Dock::say);
	connect(transitions_, &QComboBox::currentIndexChanged, this, [this] { applyTransition(); });
	connect(fadeMs_, &QSpinBox::valueChanged, this, [this] { applyTransition(); });
	connect(volume_, &QSlider::valueChanged, this, [](int v) {
		// Squared: even steps on the slider sound like even steps.
		Engine::get().setMusicVolume(float(v) / 100 * float(v) / 100);
	});
	connect(music_, &QPushButton::clicked, this, [this] {
		QMenu menu(this);
		QAction *choose = menu.addAction(tr("Choose a song..."));
		QAction *none = menu.addAction(tr("No music"));
		QAction *picked = menu.exec(music_->mapToGlobal(QPoint(0, music_->height())));
		if (picked == none)
			pickMusic("");
		if (picked != choose)
			return;
		const QString path = QFileDialog::getOpenFileName(
			this, tr("Choose a song"), QFileInfo(musicPath_).path(),
			tr("Music (*.mp3 *.m4a *.aac *.wav *.flac *.ogg *.opus);;All files (*)"));
		if (!path.isEmpty())
			pickMusic(path);
	});
	Engine::get().setMusicVolume(0.25f);
	connect(&timer_, &QTimer::timeout, this, &Dock::tick);
	refreshTransitions();
	showRunning(false);
}

// Without this, a file dropped beside the audio row would go to OBS, which
// adds it to the current scene.
void Dock::dragEnterEvent(QDragEnterEvent *ev)
{
	if (ev->mimeData()->hasUrls())
		ev->acceptProposedAction();
}

void Dock::dropEvent(QDropEvent *ev)
{
	ev->acceptProposedAction();
	say(Engine::get().running() ? tr("Drop songs and sounds on the timeline, at the moment they should play.")
				    : tr("Start the timeline first, then drop songs and sounds on it."));
}

void Dock::say(const QString &text)
{
	status_->setText(text);
	messageUntil_ = (int64_t)os_gettime_ns() + 6 * SEC;
}

void Dock::refreshScenes()
{
	// Keep the order already there; add what is new. The ticks are remembered
	// by name, so they survive OBS closing or switching scene collections.
	QStringList order;
	for (int i = 0; i < scenes_->count(); i++)
		order << scenes_->item(i)->text();
	for (const QString &n : savedScenes_)
		if (!order.contains(n))
			order << n;
	QStringList names;
	obs_frontend_source_list list = {};
	obs_frontend_get_scenes(&list);
	for (size_t i = 0; i < list.sources.num; i++)
		names << QString::fromUtf8(obs_source_get_name(list.sources.array[i]));
	obs_frontend_source_list_free(&list);
	for (const QString &n : names)
		if (!order.contains(n))
			order << n;
	QSignalBlocker block(scenes_);
	scenes_->clear();
	for (const QString &n : order) {
		if (!names.contains(n))
			continue;
		auto *item = new QListWidgetItem(n, scenes_);
		item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable | Qt::ItemIsDragEnabled);
		item->setCheckState(savedScenes_.contains(n) ? Qt::Checked : Qt::Unchecked);
	}
}

void Dock::rememberTicks()
{
	savedScenes_.clear();
	for (int i = 0; i < scenes_->count(); i++)
		if (scenes_->item(i)->checkState() == Qt::Checked)
			savedScenes_ << scenes_->item(i)->text();
}

void Dock::refreshTransitions()
{
	const QString current = transitions_->currentData().toString();
	QSignalBlocker block(transitions_);
	transitions_->clear();
	transitions_->addItem(tr("Cut"), "");
	transitions_->addItem(tr("Fade"), "fade_transition");
	const char *id;
	for (size_t i = 0; obs_enum_transition_types(i, &id); i++) {
		const QString q = QString::fromUtf8(id);
		// Stingers and image wipes need files set up; not supported yet.
		if (q == "cut_transition" || q == "fade_transition" || q == "obs_stinger_transition" || q == "wipe_transition")
			continue;
		transitions_->addItem(QString::fromUtf8(obs_source_get_display_name(id)), q);
	}
	transitions_->setCurrentIndex(std::max(0, transitions_->findData(current)));
	applyTransition();
}

void Dock::applyTransition()
{
	const QString id = transitions_->currentData().toString();
	fadeMs_->setEnabled(!id.isEmpty());
	view_->transition = id.toStdString();
	view_->duration = id.isEmpty() ? 0 : fadeMs_->value() * MS;
	Engine::get().setClickTransition(view_->transition, view_->duration);
}

void Dock::rebuildSceneButtons()
{
	while (QLayoutItem *i = sceneButtons_->takeAt(0)) {
		delete i->widget();
		delete i;
	}
	for (auto &t : Engine::get().tracks()) {
		auto *b = new QPushButton(QString::fromStdString(t.name));
		b->setObjectName(QString("timelineScene%1").arg(t.id));
		b->setCheckable(true);
		QPixmap dot(12, 12);
		dot.fill(TimelineView::colour(t.id));
		b->setIcon(QIcon(dot));
		b->setToolTip(tr("Pick this scene, then drag across the timeline where it should show"));
		const int id = t.id;
		connect(b, &QPushButton::clicked, this, [this, id](bool on) { view_->setBrush(on ? id : -1); });
		connect(view_, &TimelineView::brushChanged, b, [b, id](int brush) { b->setChecked(brush == id); });
		sceneButtons_->addWidget(b);
	}
	view_->setBrush(-1);
}

void Dock::start()
{
	std::vector<obs_source_t *> sources;
	for (int i = 0; i < scenes_->count(); i++)
		if (scenes_->item(i)->checkState() == Qt::Checked)
			if (obs_source_t *s = obs_get_source_by_name(scenes_->item(i)->text().toUtf8().constData()))
				sources.push_back(s);
	EngineSettings es;
	es.delay = delay_->value() * SEC;
	std::string error;
	const bool ok = Engine::get().start(sources, es, error);
	for (auto *s : sources)
		obs_source_release(s);
	if (!ok) {
		say(QString::fromStdString(error));
		return;
	}
	rebuildSceneButtons();
	showRunning(true);
	save();
}

void Dock::askStop()
{
	if (obs_frontend_streaming_active() &&
	    QMessageBox::question(this, tr("Stop the timeline?"),
				  tr("You are streaming. Stopping jumps viewers straight to live, with no delay. "
				     "They miss the %1 still on the timeline.")
					  .arg(clock(Engine::get().delay()))) != QMessageBox::Yes)
		return;
	stop();
}

void Dock::stop()
{
	Engine::get().stop();
	showRunning(false);
}

void Dock::showRunning(bool running)
{
	pages_->setCurrentIndex(running ? 1 : 0);
	messageUntil_ = 0;
	if (running) {
		timer_.start(50);
		return;
	}
	timer_.stop();
	refreshScenes();
	status_->setText(tr("Your mic, desktop sound and scenes are all delayed together once you start."));
}

void Dock::pickMusic(const QString &path)
{
	if (!Engine::get().setMusic(path.toStdString())) {
		say(tr("That file has no music OBS can play."));
		return;
	}
	musicPath_ = path;
	view_->musicName = QFileInfo(path).completeBaseName();
	save();
}

void Dock::tick()
{
	Engine &e = Engine::get();
	view_->update();
	const int64_t now = (int64_t)os_gettime_ns();
	if (now < messageUntil_)
		return;
	size_t bytes = 0;
	for (auto &t : e.tracks())
		bytes += t.bytes;
	const int64_t wait = e.untilOnAir();
	const std::string missed = e.takeMissedScene();
	if (!missed.empty()) {
		say(tr("\"%1\" isn't on the timeline, so viewers won't see it. Stop, tick it, and start again to add it.")
			    .arg(QString::fromStdString(missed)));
		return;
	}
	QString text = wait > 0 ? tr("Filling up: viewers see black for another %1.").arg(clock(wait))
				: tr("Viewers are %1 behind live.").arg(clock(e.delay()));
	QStringList mics;
	for (auto &n : e.soundEverywhere())
		mics << QString::fromStdString(n);
	if (!mics.isEmpty())
		text += tr(" Also delayed: %1.").arg(mics.join(", "));
	status_->setText(text + tr(" Memory: %1 MB.").arg(bytes / 1000000));
}

// OBS hides new panels at first. Show this one, once, across the whole width
// below OBS's own; after that its place is up to the user.
void Dock::placeAtBottom()
{
	auto *window = static_cast<QMainWindow *>(obs_frontend_get_main_window());
	auto *panel = qobject_cast<QDockWidget *>(parentWidget());
	if (!window || !panel)
		return;
	panel->setFloating(false);
	window->addDockWidget(Qt::BottomDockWidgetArea, panel, Qt::Vertical);
	panel->show();
	placed_ = true;
	save();
}

// Settings live in the plugin's own config file, not in the scene collection.
void Dock::load()
{
	char *path = obs_module_config_path("timeline.json");
	obs_data_t *d = obs_data_create_from_json_file_safe(path, "bak");
	bfree(path);
	if (d) {
		if (obs_data_has_user_value(d, "delay"))
			delay_->setValue((int)obs_data_get_int(d, "delay"));
		if (obs_data_has_user_value(d, "volume"))
			volume_->setValue((int)obs_data_get_int(d, "volume"));
		if (obs_data_has_user_value(d, "fade_ms"))
			fadeMs_->setValue((int)obs_data_get_int(d, "fade_ms"));
		placed_ = obs_data_get_bool(d, "placed");
		const QString song = QString::fromUtf8(obs_data_get_string(d, "music"));
		savedScenes_ = QString::fromUtf8(obs_data_get_string(d, "scenes")).split('\n', Qt::SkipEmptyParts);
		if (QFileInfo::exists(song))
			pickMusic(song);
		obs_data_release(d);
	}
	scenes_->clear();
	refreshScenes();
	if (placed_)
		return;
	for (int i = 0; i < scenes_->count(); i++) // first time: everything on
		scenes_->item(i)->setCheckState(Qt::Checked);
	placeAtBottom();
}

void Dock::save()
{
	obs_data_t *d = obs_data_create();
	obs_data_set_bool(d, "placed", placed_);
	obs_data_set_int(d, "delay", delay_->value());
	obs_data_set_int(d, "volume", volume_->value());
	obs_data_set_int(d, "fade_ms", fadeMs_->value());
	obs_data_set_string(d, "music", musicPath_.toUtf8().constData());
	obs_data_set_string(d, "scenes", savedScenes_.join('\n').toUtf8().constData());
	char *dir = obs_module_config_path("");
	os_mkdirs(dir);
	bfree(dir);
	char *path = obs_module_config_path("timeline.json");
	obs_data_save_json_safe(d, path, "tmp", "bak");
	bfree(path);
	obs_data_release(d);
}

} // namespace tl
