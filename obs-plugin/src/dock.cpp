#include "dock.hpp"
#include "engine.hpp"
#include "music.hpp"
#include "timeline-view.hpp"
#include "widgets.hpp"
#include <QComboBox>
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
#include <QSlider>
#include <QSpinBox>
#include <QStackedWidget>
#include <QToolButton>
#include <QVBoxLayout>
#include <obs-frontend-api.h>
#include <util/platform.h>

namespace tl {

constexpr int SOUNDS = 180; // width of each box of sounds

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
	next_->setToolTip(tr("The next shot viewers will see. With the mouse on the timeline: what they see at that moment."));
	top->addWidget(next_, 0, Qt::AlignTop);
	top->addSpacing(8);
	auto *middle = new QVBoxLayout;
	middle->addLayout(tools);
	cameras_ = new QHBoxLayout;
	middle->addLayout(cameras_);
	middle->addStretch(1);
	top->addLayout(middle, 1);
	songs_ = addSoundBox(top, Lane::Music, tr("Songs"));
	effects_ = addSoundBox(top, Lane::Effects, tr("Sound effects"));
	v->addLayout(top);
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
	// Squared: even steps on the slider sound like even steps.
	connect(view_->musicVolume, &QSlider::valueChanged, this,
		[](int v) { Engine::get().setMusicVolume(float(v) / 100 * float(v) / 100); });
	connect(view_->effectsVolume, &QSlider::valueChanged, this,
		[](int v) { Engine::get().setEffectsVolume(float(v) / 100 * float(v) / 100); });
	Engine::get().setMusicVolume(0.25f);
	Engine::get().setEffectsVolume(0.25f);
	connect(&timer_, &QTimer::timeout, this, &Dock::tick);
	refreshTransitions();
	showRunning(false);
}

// Without this, a file dropped beside the tracks would go to OBS, which adds
// it to the current scene. It goes into the box of sounds instead.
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
	box->setFixedWidth(SOUNDS);
	box->setMinimumHeight(60);
	box->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Ignored);
	row->addLayout(column);
	connect(plus, &QToolButton::clicked, this, [this, box] {
		keep(QFileDialog::getOpenFileNames(this, tr("Add sounds"), {},
						   tr("Sound (*.mp3 *.m4a *.aac *.wav *.flac *.ogg *.opus);;All files (*)")),
		     box);
	});
	connect(box, &SoundBox::dropped, this, [this, box](const QStringList &files) { keep(files, box); });
	connect(box, &SoundBox::changed, this, &Dock::save);
	connect(box, &SoundBox::loop, this, &Dock::pickMusic);
	connect(box, &SoundBox::play, this, [this, lane](const QString &path) { playNow(path, lane); });
	return box;
}

// Adds files to a box of sounds; without one, short sounds are effects and
// long ones are songs.
void Dock::keep(const QStringList &files, SoundBox *box)
{
	int added = 0;
	QStringList bad;
	for (const QString &path : files) {
		const Music sound(path.toStdString(), 48000, false);
		if (!sound.ok()) {
			bad << QFileInfo(path).fileName();
			continue;
		}
		SoundBox *to = box ? box : sound.length() < 30 * SEC ? effects_ : songs_;
		added += to->add(path);
	}
	blog(LOG_INFO, "[timeline] %d file(s) for the sound boxes: %d added, %d not playable", int(files.size()), added,
	     int(bad.size()));
	if (added)
		save();
	if (files.isEmpty() && !box)
		say(tr("That's a link, not a file on this computer. Download the sound first, then drop the file."));
	else if (!bad.isEmpty())
		say(tr("OBS can't play \"%1\" as sound.").arg(bad.join("\", \"")));
	else if (added && !Engine::get().running())
		say(tr("Added to your sounds. They're ready to drag in once you start the timeline."));
}

// Effects land on "happening now"; a song waits for the one before it.
void Dock::playNow(const QString &path, Lane lane)
{
	Engine &e = Engine::get();
	int64_t t = e.liveEdge();
	if (lane == Lane::Music)
		t = std::max(t, e.clips().musicEnd());
	if (e.addClip(path.toStdString(), lane, t) < 0)
		say(tr("OBS can't play \"%1\" as sound.").arg(QFileInfo(path).fileName()));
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
	cameras_->addStretch(1);
	view_->setBrush(-1);
	sizePictures();
}

// The taller the panel, the larger the pictures.
void Dock::sizePictures()
{
	const int top = std::clamp(height() * 45 / 100, 150, 360);
	next_->grow(top, width() / 3);
	const int room = width() - next_->maximumWidth() - 2 * SOUNDS - 80;
	for (auto &c : boxes_)
		c.box->grow(top - 40, std::max(90, room / int(boxes_.size()) - 6));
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
	showRunning(true);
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

// The cameras as they are now or, with the mouse on the timeline, as they
// were at that moment. The large box shows the next shot, or what the edit
// has at the mouse.
void Dock::showPictures()
{
	Engine &e = Engine::get();
	const int64_t playhead = e.playhead(), at = view_->hovered();
	const int onAir = e.untilOnAir() > 0 ? -1 : e.onAir();
	auto name = [&](int id) {
		for (auto &c : boxes_)
			if (c.id == id)
				return c.name;
		return QString();
	};
	for (auto &c : boxes_)
		c.box->setPicture(at == NONE ? e.livePicture(c.id) : e.pictureAt(c.id, at), c.name, c.id == onAir);
	if (at != NONE) {
		const int track = e.edl().at(at).to;
		const QString when = at >= playhead ? tr("In %1").arg(clockText(at - playhead))
						    : tr("%1 ago").arg(clockText(playhead - at));
		next_->setPicture(e.pictureAt(track, at), QString("%1: %2").arg(when, name(track)), false);
		return;
	}
	const auto blocks = e.edl().blocks(std::max(playhead, e.startedAt()), e.liveEdge());
	for (size_t i = 1; i < blocks.size(); i++) {
		if (blocks[i].track == blocks[i - 1].track)
			continue;
		const int track = blocks[i].track;
		next_->setPicture(e.pictureAt(track, blocks[i].start + e.edl().at(blocks[i].start).duration / 2),
				  tr("Next in %1: %2").arg(clockText(blocks[i].start - playhead), name(track)), false);
		return;
	}
	next_->setPicture(nullptr, tr("Next shot: no cut coming up"), false);
}

void Dock::tick()
{
	Engine &e = Engine::get();
	view_->update();
	showPictures();
	const int64_t now = (int64_t)os_gettime_ns();
	if (now < messageUntil_)
		return;
	size_t bytes = e.previewBytes();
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

static const char *keyOf(const SoundBox *box)
{
	return box->lane == Lane::Music ? "songs" : "sound_effects";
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
		if (obs_data_has_user_value(d, "effects_volume"))
			view_->effectsVolume->setValue((int)obs_data_get_int(d, "effects_volume"));
		for (auto *box : {songs_, effects_})
			for (const QString &f : QString::fromUtf8(obs_data_get_string(d, keyOf(box)))
							.split('\n', Qt::SkipEmptyParts))
				box->add(f);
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
	obs_data_set_int(d, "volume", view_->musicVolume->value());
	obs_data_set_int(d, "effects_volume", view_->effectsVolume->value());
	for (auto *box : {songs_, effects_})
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
