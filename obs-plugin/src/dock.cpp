#include "dock.hpp"
#include "engine.hpp"
#include "music.hpp"
#include "timeline-view.hpp"
#include "widgets.hpp"
#include <QComboBox>
#include <QDateTime>
#include <QDockWidget>
#include <QDragEnterEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMainWindow>
#include <QMessageBox>
#include <QMimeData>
#include <QPushButton>
#include <QShortcut>
#include <QSlider>
#include <QSpinBox>
#include <QStackedWidget>
#include <QToolButton>
#include <QVBoxLayout>
#include <obs-frontend-api.h>
#include <util/platform.h>

namespace tl {

constexpr int BOX = 150; // width of each box of files
constexpr int64_t CLIP = 30 * SEC;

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

	// While running: tools, then previews and sounds, then the timeline.
	auto *run = new QWidget;
	auto *v = new QVBoxLayout(run);
	v->setContentsMargins(0, 0, 0, 0);
	auto *tools = new QHBoxLayout;
	play_ = new QPushButton(tr("Play"));
	play_->setObjectName("timelinePlay");
	play_->setToolTip(tr("See and hear the timeline from the blue line. Only you hear it. Shortcut: space"));
	play_->setMinimumWidth(80);
	tools->addWidget(play_);
	hear_ = new QComboBox;
	hear_->setObjectName("timelineHear");
	hear_->setToolTip(tr("What you see and hear when you press Play"));
	tools->addWidget(hear_);
	loudness_ = new QSlider(Qt::Horizontal);
	loudness_->setObjectName("timelineLoudness");
	loudness_->setRange(0, 100);
	loudness_->setValue(100);
	loudness_->setFixedWidth(80);
	loudness_->setToolTip(tr("How loud you hear it. Viewers are not affected."));
	tools->addWidget(loudness_);
	auto *clip = new QPushButton(tr("Clip"));
	clip->setObjectName("timelineClip");
	clip->setToolTip(tr("Save the last 30 seconds viewers saw, up to the red line, and put it with your videos"));
	tools->addWidget(clip);
	tools->addSpacing(16);
	tools->addWidget(new QLabel(tr("New cuts:")));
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
	auto *stopButton = new QPushButton(tr("Stop"));
	stopButton->setObjectName("timelineStop");
	tools->addWidget(stopButton);
	auto *top = new QHBoxLayout;
	next_ = new PictureBox(QColor());
	next_->setObjectName("timelineNext");
	next_->setToolTip(tr("The next shot viewers will see"));
	monitor_ = new PictureBox(QColor(), this);
	monitor_->setObjectName("timelineMonitor");
	monitor_->setToolTip(tr("Click to play or pause"));
	auto *middle = new QVBoxLayout;
	middle->addLayout(tools);
	auto *pictures = new QHBoxLayout;
	cameras_ = new QHBoxLayout;
	pictures->addLayout(cameras_);
	pictures->addStretch(1);
	pictures->addWidget(next_, 0, Qt::AlignTop);
	middle->addLayout(pictures);
	middle->addStretch(1);
	top->addLayout(middle, 1);
	videos_ = addSoundBox(top, Lane::Video, tr("Videos"));
	songs_ = addSoundBox(top, Lane::Music, tr("Songs"));
	effects_ = addSoundBox(top, Lane::Effects, tr("Sound effects"));
	v->addLayout(top, 11);
	view_ = new TimelineView;
	v->addWidget(view_, 9);
	pages_->addWidget(run);

	connect(start_, &QPushButton::clicked, this, &Dock::start);
	connect(stopButton, &QPushButton::clicked, this, &Dock::askStop);
	connect(scenes_, &QListWidget::itemChanged, this, &Dock::rememberTicks);
	connect(scenes_->model(), &QAbstractItemModel::rowsMoved, this, &Dock::rememberTicks);
	connect(play_, &QPushButton::clicked, this, &Dock::playOrPause);
	connect(clip, &QPushButton::clicked, this, &Dock::saveClip);
	connect(monitor_, &PictureBox::clicked, this, &Dock::playOrPause);
	for (QWidget *w : {static_cast<QWidget *>(this), static_cast<QWidget *>(monitor_)})
		connect(new QShortcut(Qt::Key_Space, w, nullptr, nullptr, Qt::WidgetWithChildrenShortcut),
			&QShortcut::activated, this, &Dock::playOrPause);
	connect(view_, &TimelineView::cursorMoved, this, [this](int64_t t, bool done) {
		// Silent while it is dragged, then on from there.
		Engine &e = Engine::get();
		if (e.review() && e.review()->playing() && !done) {
			e.pauseReview();
			playOn_ = true;
		} else if (done && (playOn_ || (e.review() && e.review()->playing()))) {
			playOn_ = false;
			e.playReview(t);
			playTimer_.start(8);
		}
	});
	connect(hear_, &QComboBox::currentIndexChanged, this, [this] {
		if (Review *r = Engine::get().review())
			r->listenTo(hear_->currentData().toInt());
	});
	connect(loudness_, &QSlider::valueChanged, this, [](int v) {
		if (Review *r = Engine::get().review())
			r->setVolume(float(v) / 100 * float(v) / 100);
	});
	connect(view_, &TimelineView::refused, this, &Dock::say);
	connect(transitions_, &QComboBox::currentIndexChanged, this, [this] { applyTransition(); });
	connect(fadeMs_, &QSpinBox::valueChanged, this, [this] { applyTransition(); });
	// Squared: even steps on the slider sound like even steps.
	auto volume = [this](QSlider *s, Lane lane) {
		auto set = [lane](int v) { Engine::get().setVolume(lane, float(v) / 100 * float(v) / 100); };
		connect(s, &QSlider::valueChanged, this, set);
		set(s->value());
	};
	volume(view_->videoVolume, Lane::Video);
	volume(view_->musicVolume, Lane::Music);
	volume(view_->effectsVolume, Lane::Effects);
	connect(&timer_, &QTimer::timeout, this, &Dock::tick);
	playTimer_.setTimerType(Qt::PreciseTimer);
	connect(&playTimer_, &QTimer::timeout, this, [this] {
		Review *r = Engine::get().review();
		if (!r || !r->playing()) {
			playTimer_.stop();
			// To tell from a log whether it ran smoothly.
			if (shownCount_ > 30)
				blog(LOG_INFO, "[timeline] preview played %d pictures in %.1f s, longest wait %.0f ms", shownCount_,
				     double(lastShown_ - firstShown_) / 1e9, double(longestWait_) / 1e6);
			shownCount_ = 0;
			return;
		}
		showMonitor();
		if (++plays_ % 4 == 0)
			view_->update();
	});
	refreshTransitions();
	showRunning(false);
}

// Without this, a file dropped beside the tracks would go to OBS, which adds
// it to the current scene. It goes into one of the boxes instead.
void Dock::dragEnterEvent(QDragEnterEvent *ev)
{
	if (ev->mimeData()->hasUrls()) {
		ev->setDropAction(Qt::CopyAction);
		ev->accept();
	}
}

void Dock::dropEvent(QDropEvent *ev)
{
	ev->setDropAction(Qt::CopyAction);
	ev->accept();
	keep(filesIn(ev->mimeData()), nullptr);
}

SoundBox *Dock::addSoundBox(QHBoxLayout *row, Lane lane, const QString &title)
{
	auto *box = new SoundBox(lane);
	auto *column = new QVBoxLayout;
	column->setSpacing(2);
	auto *head = new QHBoxLayout;
	head->addWidget(new QLabel(title));
	head->addStretch(1);
	auto *plus = new QToolButton;
	plus->setText("+");
	plus->setToolTip(tr("Add files to keep ready. You can also drop them here."));
	head->addWidget(plus);
	column->addLayout(head);
	column->addWidget(box);
	box->setFixedWidth(BOX);
	box->setMinimumHeight(60);
	box->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Ignored);
	row->addLayout(column);
	connect(plus, &QToolButton::clicked, this, [this, box] {
		const QString types = box->lane == Lane::Video
					      ? tr("Video (*.mp4 *.mov *.mkv *.webm *.avi *.m4v *.ts *.flv);;All files (*)")
					      : tr("Sound (*.mp3 *.m4a *.aac *.wav *.flac *.ogg *.opus);;All files (*)");
		keep(QFileDialog::getOpenFileNames(this, tr("Add files"), {}, types), box);
	});
	connect(box, &SoundBox::dropped, this, [this, box](const QStringList &files) { keep(files, box); });
	connect(box, &SoundBox::changed, this, &Dock::save);
	connect(box, &SoundBox::loop, this, &Dock::pickMusic);
	connect(box, &SoundBox::play, this, [this, lane](const QString &path) { playNow(path, lane); });
	return box;
}

// Adds files to a box; without one, videos go with the videos, short sounds
// are effects and long ones are songs.
void Dock::keep(const QStringList &files, SoundBox *box)
{
	int added = 0;
	QStringList bad;
	for (const QString &path : files) {
		SoundBox *to = box;
		const bool video = (!box || box == videos_) && hasVideo(path.toStdString());
		if (video) {
			to = videos_;
		} else {
			const Music sound(path.toStdString(), 48000, false);
			if (!sound.ok() || box == videos_) {
				bad << QFileInfo(path).fileName();
				continue;
			}
			if (!box)
				to = sound.length() < 30 * SEC ? effects_ : songs_;
		}
		added += to->add(path);
	}
	blog(LOG_INFO, "[timeline] %d file(s) for the boxes: %d added, %d not playable", int(files.size()), added,
	     int(bad.size()));
	if (added)
		save();
	if (files.isEmpty() && !box)
		say(tr("That's a link, not a file on this computer. Download it first, then drop the file."));
	else if (!bad.isEmpty())
		say((box == videos_ ? tr("There is no video OBS can play in \"%1\".") : tr("OBS can't play \"%1\"."))
			    .arg(bad.join("\", \"")));
	else if (added && !Engine::get().running())
		say(tr("Added. Ready to drag in once you start the timeline."));
}

// "Clip": what viewers saw in the half minute up to the red line.
void Dock::saveClip()
{
	Engine &e = Engine::get();
	const int64_t length = std::min(CLIP, e.playhead() - e.startedAt());
	if (length < SEC) {
		say(tr("Nothing has gone out yet, so there is nothing to clip."));
		return;
	}
	char *dir = obs_frontend_get_current_record_output_path(); // where OBS puts recordings
	const QString folder = QString::fromUtf8(dir);
	bfree(dir);
	os_mkdirs(folder.toUtf8().constData());
	const QString path = folder + "/" + QDateTime::currentDateTime().toString("'Clip' h-mm-ss AP MMM d") + ".mp4";
	const int64_t saved = e.saveClip(path.toStdString(), length);
	if (saved <= 0) {
		say(tr("The clip could not be saved in %1.").arg(folder));
		return;
	}
	videos_->add(path);
	save();
	say(tr("Saved the last %1 that went out. It's in your videos, ready to drag onto the timeline.").arg(clockText(saved)));
}

// Effects and videos land on "happening now"; a song waits for the one before it.
void Dock::playNow(const QString &path, Lane lane)
{
	Engine &e = Engine::get();
	int64_t t = e.liveEdge();
	if (lane == Lane::Music)
		t = std::max(t, e.clips().musicEnd());
	if (e.addClip(path.toStdString(), lane, t) < 0)
		say(tr("OBS can't play \"%1\".").arg(QFileInfo(path).fileName()));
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
	while (QLayoutItem *i = cameras_->takeAt(0)) {
		delete i->widget();
		delete i;
	}
	boxes_.clear();
	for (auto &t : Engine::get().tracks()) {
		auto *b = new PictureBox(TimelineView::colour(t.id));
		b->setObjectName(QString("timelineScene%1").arg(t.id));
		b->setCheckable(true);
		b->setToolTip(tr("Click this camera, then drag across the timeline where it should show"));
		const int id = t.id;
		connect(b, &PictureBox::clicked, this, [this, id](bool on) { view_->setBrush(on ? id : -1); });
		connect(view_, &TimelineView::brushChanged, b, [b, id](int brush) { b->setChecked(brush == id); });
		cameras_->addWidget(b, 0, Qt::AlignTop);
		boxes_.push_back({id, QString::fromStdString(t.name), b});
	}
	view_->setBrush(-1);
	sizePictures();
}

// The taller the panel, the larger the pictures.
void Dock::sizePictures()
{
	// What the timeline and the line of text below leave for this row.
	const int top = std::clamp(std::min((height() - 40) * 55 / 100, height() - 40 - view_->minimumSizeHint().height()), 120, 480);
	const int room = width() - 3 * BOX - 70;
	for (auto &c : boxes_)
		c.box->grow(top - 40, std::max(90, room / int(boxes_.size() + 1) - 6));
	next_->grow(top - 40, std::max(90, room / int(boxes_.size() + 1) - 6));
}

void Dock::resizeEvent(QResizeEvent *ev)
{
	QWidget::resizeEvent(ev);
	sizePictures();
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
	view_->newPage();
	{
		QSignalBlocker block(hear_);
		hear_->clear();
		hear_->addItem(tr("The edit"), -1);
		for (auto &c : boxes_)
			hear_->addItem(tr("Only %1").arg(c.name), c.id);
	}
	Engine::get().review()->setVolume(float(loudness_->value()) / 100 * float(loudness_->value()) / 100);
	showRunning(true);
	if (!monitorPlaced_)
		placeMonitor();
	save();
}

void Dock::askStop()
{
	if (obs_frontend_streaming_active() &&
	    QMessageBox::question(this, tr("Stop the timeline?"),
				  tr("You are streaming. Stopping jumps viewers straight to live, with no delay. "
				     "They miss the %1 still on the timeline.")
					  .arg(clockText(Engine::get().delay()))) != QMessageBox::Yes)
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
	view_->loopName = QFileInfo(path).completeBaseName();
	save();
}

void Dock::playOrPause()
{
	Engine &e = Engine::get();
	Review *r = e.review();
	if (!r)
		return;
	if (r->playing()) {
		e.pauseReview();
		return;
	}
	if (view_->cursor() == NONE)
		view_->placeCursor(e.playhead() + SEC);
	if (view_->cursor() == NONE) {
		say(tr("There is nothing recorded to play yet."));
		return;
	}
	const std::string desktop = e.playReview(view_->cursor());
	playTimer_.start(8); // so no picture is shown late
	if (!desktop.empty())
		say(tr("While you listen, viewers don't get \"%1\", or they would hear this too.")
			    .arg(QString::fromStdString(desktop)));
}

// The big picture: what plays, what the mouse is on, or the blue line. Else
// the next shot.
void Dock::showMonitor()
{
	Engine &e = Engine::get();
	Review *r = e.review();
	if (!monitor_ || !r)
		return;
	const int64_t playhead = e.playhead();
	if (r->playing()) {
		view_->follow(r->position());
		int next = -1;
		int64_t cut = 0;
		if (hear_->currentData().toInt() < 0) {
			const auto blocks = e.edl().blocks(r->position(), r->position() + 2 * SEC);
			if (blocks.size() > 1) {
				next = blocks[1].track;
				cut = blocks[1].start;
			}
		}
		r->comingUp(next, cut);
	}
	play_->setText(r->playing() ? tr("Pause") : tr("Play"));
	int track = -1;
	int64_t t = view_->lookingAt(track);
	if (t == NONE) {
		t = view_->cursor();
		track = hear_->currentData().toInt();
	}
	if (t == NONE) {
		const auto blocks = e.edl().blocks(std::max(playhead, e.startedAt()), e.liveEdge());
		if (blocks.size() < 2) {
			for (auto &c : boxes_)
				if (c.id == blocks[0].track)
					monitor_->setPicture(e.livePicture(c.id), tr("%1, happening now").arg(c.name), false);
			return;
		}
		t = blocks[1].start;
	}
	const int64_t ahead = t - playhead;
	auto caption = [&](const QString &name) {
		return ahead >= 0 ? tr("%1, goes out in %2").arg(name, clockText(ahead))
				  : tr("%1, went out %2 ago").arg(name, clockText(-ahead));
	};
	if (ClipInfo c; track < 0 && e.clips().videoAt(t, c)) {
		const int id = 1000 + c.id; // apart from the cameras
		r->lookAtFile(id, t, c.media(), c.origin());
		const SmallPicturePtr p = r->seen(id, t);
		if (!p && waitForPicture())
			return;
		if (p) {
			missingSince_ = 0;
			countPicture(p);
		}
		monitor_->setPicture(p, caption(QFileInfo(QString::fromStdString(c.path)).completeBaseName()),
				     false);
		return;
	}
	if (track < 0)
		track = e.edl().at(t).to;
	QString name;
	for (auto &c : boxes_)
		if (c.id == track)
			name = c.name;
	SmallPicturePtr p;
	const bool sharp = t >= e.rewindLimit(); // older pictures are only kept small
	if (sharp) {
		r->look(track, t);
		p = r->seen(track, t);
	}
	if (!p && sharp && waitForPicture())
		return;
	if (p) {
		missingSince_ = 0;
		countPicture(p);
	}
	if (!p)
		p = e.pictureAt(track, t);
	monitor_->setPicture(p, caption(name), false);
}

// The last picture stays until the right one is ready, rather than a blurry one
// flashing by. Not for long when dragging, where any picture beats none.
bool Dock::waitForPicture()
{
	const int64_t now = (int64_t)os_gettime_ns();
	if (!missingSince_)
		missingSince_ = now;
	const Review *r = Engine::get().review();
	return (r && r->playing()) || now - missingSince_ < 200 * MS;
}

void Dock::countPicture(const SmallPicturePtr &p)
{
	if (!Engine::get().review()->playing() || p == shown_)
		return;
	shown_ = p;
	const int64_t now = (int64_t)os_gettime_ns();
	if (!shownCount_++)
		firstShown_ = now, longestWait_ = 0;
	else
		longestWait_ = std::max(longestWait_, now - lastShown_);
	lastShown_ = now;
}

void Dock::showNextVideo(const ClipInfo &video)
{
	if (nextVideo_ != video.id) {
		nextVideo_ = video.id;
		nextVideoPicture_ = nullptr;
		FilePicture first;
		if (VideoReader file(video.media(), 480, 270); file.ok() && file.at(video.offset, first)) {
			auto p = std::make_shared<SmallPicture>();
			p->width = first.width;
			p->height = first.height;
			p->bgrx = std::move(first.bgrx);
			nextVideoPicture_ = p;
		}
	}
	next_->setPicture(nextVideoPicture_,
			  tr("Next in %1: %2")
				  .arg(clockText(video.start - Engine::get().playhead()),
				       QFileInfo(QString::fromStdString(video.path)).completeBaseName()),
			  false);
}

// The cameras as they are now or, when looking at another moment, as they
// were then. The last box shows the next shot.
void Dock::showPictures()
{
	Engine &e = Engine::get();
	int painted = -1;
	const int64_t playhead = e.playhead(), looking = view_->lookingAt(painted), at = looking != NONE ? looking : view_->cursor();
	ClipInfo video;
	const bool covered = e.clips().videoAt(playhead, video);
	const int onAir = e.untilOnAir() > 0 ? -1 : !covered ? e.onAir() : video.footage ? video.footage->track : -1;
	auto name = [&](int id) {
		for (auto &c : boxes_)
			if (c.id == id)
				return c.name;
		return QString();
	};
	for (auto &c : boxes_)
		c.box->setPicture(at == NONE ? e.livePicture(c.id) : e.pictureAt(c.id, at), c.name, c.id == onAir);
	int64_t videoStart = INT64_MAX;
	for (auto &c : e.clips().list())
		if ((c.lane == Lane::Video || c.footage) && c.start > playhead && c.start < videoStart) {
			video = c;
			videoStart = c.start;
		}
	const auto blocks = e.edl().blocks(std::max(playhead, e.startedAt()), e.liveEdge());
	for (size_t i = 1; i < blocks.size() && blocks[i].start < videoStart; i++) {
		if (blocks[i].track == blocks[i - 1].track)
			continue;
		const int track = blocks[i].track;
		next_->setPicture(e.pictureAt(track, blocks[i].start + e.edl().at(blocks[i].start).duration / 2),
				  tr("Next in %1: %2").arg(clockText(blocks[i].start - playhead), name(track)), false);
		return;
	}
	if (videoStart != INT64_MAX) {
		showNextVideo(video);
		return;
	}
	next_->setPicture(nullptr, tr("Next shot: no cut coming up"), false);
}

void Dock::tick()
{
	Engine &e = Engine::get();
	view_->update();
	showMonitor();
	showPictures();
	const int64_t now = (int64_t)os_gettime_ns();
	if (now < messageUntil_)
		return;
	size_t bytes = e.previewBytes() + e.clipBytes();
	for (auto &t : e.tracks())
		bytes += t.bytes;
	const int64_t wait = e.untilOnAir();
	const std::string missed = e.takeMissedScene();
	if (!missed.empty()) {
		say(tr("\"%1\" isn't on the timeline, so viewers won't see it. Stop, tick it, and start again to add it.")
			    .arg(QString::fromStdString(missed)));
		return;
	}
	QString text = wait > 0 ? tr("Filling up: viewers see black for another %1.").arg(clockText(wait))
				: tr("Viewers are %1 behind live.").arg(clockText(e.delay()));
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

// The big picture starts out beside OBS's own, about as large.
void Dock::placeMonitor()
{
	auto *window = static_cast<QMainWindow *>(obs_frontend_get_main_window());
	auto *panel = monitor_ ? qobject_cast<QDockWidget *>(monitor_->parentWidget()) : nullptr;
	if (!window || !panel)
		return;
	panel->setFloating(false);
	window->setCorner(Qt::BottomRightCorner, Qt::BottomDockWidgetArea); // keeps the timeline wide
	window->addDockWidget(Qt::RightDockWidgetArea, panel);
	panel->show();
	window->resizeDocks({panel}, {window->width() * 42 / 100}, Qt::Horizontal);
	if (auto *timeline = qobject_cast<QDockWidget *>(parentWidget()); timeline && !timeline->isFloating())
		window->resizeDocks({timeline}, {window->height() * 42 / 100}, Qt::Vertical);
	monitorPlaced_ = true;
	save();
}

static const char *keyOf(const SoundBox *box)
{
	return box->lane == Lane::Video ? "videos" : box->lane == Lane::Music ? "songs" : "sound_effects";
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
			view_->musicVolume->setValue((int)obs_data_get_int(d, "volume"));
		if (obs_data_has_user_value(d, "video_volume"))
			view_->videoVolume->setValue((int)obs_data_get_int(d, "video_volume"));
		if (obs_data_has_user_value(d, "effects_volume"))
			view_->effectsVolume->setValue((int)obs_data_get_int(d, "effects_volume"));
		for (auto *box : {videos_, songs_, effects_})
			for (const QString &f : QString::fromUtf8(obs_data_get_string(d, keyOf(box)))
							.split('\n', Qt::SkipEmptyParts))
				box->add(f);
		if (obs_data_has_user_value(d, "fade_ms"))
			fadeMs_->setValue((int)obs_data_get_int(d, "fade_ms"));
		placed_ = obs_data_get_bool(d, "placed");
		monitorPlaced_ = obs_data_get_bool(d, "monitor_placed");
		if (obs_data_has_user_value(d, "review_volume"))
			loudness_->setValue((int)obs_data_get_int(d, "review_volume"));
		const QString song = QString::fromUtf8(obs_data_get_string(d, "music"));
		savedScenes_ = QString::fromUtf8(obs_data_get_string(d, "scenes")).split('\n', Qt::SkipEmptyParts);
		if (QFileInfo::exists(song))
			pickMusic(song);
		obs_data_release(d);
	}
	if (auto *w = static_cast<QMainWindow *>(obs_frontend_get_main_window()); w && monitorPlaced_)
		w->setCorner(Qt::BottomRightCorner, Qt::BottomDockWidgetArea);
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
	obs_data_set_bool(d, "monitor_placed", monitorPlaced_);
	obs_data_set_int(d, "review_volume", loudness_->value());
	obs_data_set_int(d, "delay", delay_->value());
	obs_data_set_int(d, "volume", view_->musicVolume->value());
	obs_data_set_int(d, "video_volume", view_->videoVolume->value());
	obs_data_set_int(d, "effects_volume", view_->effectsVolume->value());
	for (auto *box : {videos_, songs_, effects_})
		obs_data_set_string(d, keyOf(box), box->files().join('\n').toUtf8().constData());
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
