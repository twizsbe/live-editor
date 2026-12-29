#include "timeline-view.hpp"
#include "engine.hpp"
#include <QApplication>
#include <QKeyEvent>
#include <QToolButton>
#include <QWheelEvent>
#include <cmath>
#include <QContextMenuEvent>
#include <QDir>
#include <QDragEnterEvent>
#include <QFileInfo>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QSlider>

namespace tl {

constexpr double GRAB = 7;      // how close to an edge counts as on it
constexpr double HEADER = 116;  // track names and volumes
constexpr double RULER = 39;
constexpr double ROW = 32;
constexpr double GAP = 5;
constexpr double HANDLE = 9;    // fade handles sit this far inside
constexpr int64_t CLOSEST = 5 * SEC;

QString clockText(int64_t ns)
{
	const int64_t s = (ns + SEC / 2) / SEC;
	return QString("%1:%2").arg(s / 60).arg(s % 60, 2, 10, QChar('0'));
}

QStringList filesIn(const QMimeData *data)
{
	QStringList files;
	for (const QUrl &url : data->urls()) {
		const QFileInfo info(url.toLocalFile());
		if (!info.isDir()) {
			if (info.exists())
				files << info.filePath();
			continue;
		}
		for (const QFileInfo &f : QDir(info.filePath()).entryInfoList(QDir::Files, QDir::Name))
			files << f.filePath();
	}
	return files;
}

QColor TimelineView::colour(int track)
{
	static const QColor c[] = {QColor("#e07a5f"), QColor("#3d9970"), QColor("#4a7fd6"), QColor("#c79a2e"),
				   QColor("#9b6bc9"), QColor("#2a9d9d"), QColor("#c75c8f"), QColor("#7a8450")};
	return c[size_t(std::max(track, 0)) % std::size(c)];
}

static QColor laneColour(Lane lane)
{
	return lane == Lane::Video ? QColor("#8a63d2") : lane == Lane::Music ? QColor("#2f9e6e") : QColor("#b8862b");
}

TimelineView::TimelineView(QWidget *parent) : QWidget(parent)
{
	setMouseTracking(true);
	setAcceptDrops(true);
	setFocusPolicy(Qt::ClickFocus); // so the space bar plays
	setObjectName("timelineView");
	auto slider = [this](const char *name, const QString &tip) {
		auto *s = new QSlider(Qt::Horizontal, this);
		s->setObjectName(name);
		s->setRange(0, 100);
		s->setValue(50);
		s->setToolTip(tip);
		return s;
	};
	videoVolume = slider("timelineVideoVolume", tr("Volume of the videos track"));
	videoVolume->setValue(100);
	musicVolume = slider("timelineVolume", tr("Volume of the music track"));
	effectsVolume = slider("timelineEffectsVolume", tr("Volume of the sound effects track"));
	auto button = [this](const char *name, const QString &text, const QString &tip, double factor) {
		auto *b = new QToolButton(this);
		b->setObjectName(name);
		b->setText(text);
		b->setToolTip(tip);
		b->setAutoRepeat(true);
		b->setFocusPolicy(Qt::NoFocus);
		connect(b, &QToolButton::clicked, this, [this, factor] {
			const QRectF v = cameras();
			const double c = cursor_ == NONE ? -1 : xOf(cursor_);
			zoom(factor, c >= v.left() && c <= v.right() ? c : v.center().x());
		});
		return b;
	};
	zoomOut_ = button("timelineZoomOut", QStringLiteral("\u2212"), tr("Zoom out (or scroll down over the timeline)"), 1 / 0.7);
	zoomIn_ = button("timelineZoomIn", "+", tr("Zoom in, to get at short sounds (or scroll up over the timeline)"), 0.7);
	zoomOut_->setGeometry(6, 1, 26, 19);
	zoomIn_->setGeometry(34, 1, 26, 19);
	qApp->installEventFilter(this); // the A key counts wherever the keyboard is
}

void TimelineView::setBrush(int track)
{
	brush_ = track;
	paintFrom_ = NONE;
	emit brushChanged(track);
	update();
}

// ---- Where things are -----------------------------------------------------

QRectF TimelineView::cameras() const
{
	const double top = RULER + ROW + GAP, below = 2 * (ROW + GAP) + 4;
	return QRectF(HEADER, top, width() - HEADER - 8, std::max(30.0, height() - top - below));
}

QRectF TimelineView::row(Lane lane) const
{
	const QRectF v = cameras();
	if (lane == Lane::Footage)
		return v;
	const double y = lane == Lane::Video   ? RULER
			 : lane == Lane::Music ? v.bottom() + GAP
					       : v.bottom() + ROW + 2 * GAP;
	return QRectF(v.left(), y, v.width(), ROW);
}

Lane TimelineView::laneAt(double y) const
{
	return y < cameras().bottom() + GAP / 2             ? Lane::Video
	       : y < row(Lane::Effects).top() - GAP / 2 ? Lane::Music
							: Lane::Effects;
}

bool TimelineView::onCameras(double y) const
{
	return y >= cameras().top() - 2 && y <= cameras().bottom() + 2;
}

void TimelineView::resizeEvent(QResizeEvent *)
{
	for (Lane l : LANES) {
		QSlider *s = l == Lane::Video ? videoVolume : l == Lane::Music ? musicVolume : effectsVolume;
		s->setGeometry(6, int(row(l).top()) + 14, int(HEADER) - 16, 18);
	}
}

void TimelineView::newPage()
{
	pageStart_ = cursor_ = NONE;
	zoomed_ = 0;
}

void TimelineView::placeCursor(int64_t t)
{
	const Engine &e = Engine::get();
	const int64_t first = e.rewindLimit(), last = e.liveEdge() - 300 * MS;
	cursor_ = t == NONE || first > last ? NONE : std::clamp(t, first, last);
	update();
}

void TimelineView::pointCursor(double x, bool done)
{
	placeCursor(timeAt(x));
	if (cursor_ != NONE)
		emit cursorMoved(cursor_, done);
}

int64_t TimelineView::lookingAt(int &track) const
{
	track = brush_;
	if (paintFrom_ == NONE || mouse_.x() < cameras().left())
		return NONE;
	const Engine &e = Engine::get();
	return std::clamp(timeAt(mouse_.x()), e.startedAt(), std::max(e.startedAt(), e.liveEdge() - 1));
}

// The page holds twice the delay, so the red line and "happening now" both
// have room to move. Never turns while something is being dragged.
void TimelineView::turnPage()
{
	Engine &e = Engine::get();
	const int64_t live = e.liveEdge(), whole = 2 * e.delay();
	if (zoomed_) {
		pageLength_ = zoomed_;
		// The blue line stays in sight while it plays.
		if (cursor_ != NONE && e.review() && e.review()->playing() && !busy() &&
		    (cursor_ < pageStart_ || cursor_ > pageStart_ + pageLength_ * 97 / 100))
			pageStart_ = cursor_ - pageLength_ / 20;
		const int64_t first = std::max(e.startedAt(), e.playhead() - whole) - pageLength_ / 20;
		pageStart_ = std::clamp(pageStart_, first, std::max(first, live + e.delay() - pageLength_));
		return;
	}
	pageLength_ = whole;
	const bool full = live > pageStart_ + pageLength_ * 97 / 100;
	if (pageStart_ == NONE || (full && !busy()))
		pageStart_ = e.playhead() - pageLength_ * 5 / 100;
}

// Closer to or further from what is at x, which stays where it is.
void TimelineView::zoom(double factor, double x)
{
	const Engine &e = Engine::get();
	if (!e.running() || pageStart_ == NONE || busy())
		return;
	const QRectF v = cameras();
	const int64_t t = timeAt(x), length = std::max(std::min(CLOSEST, 2 * e.delay()), int64_t(double(pageLength_) * factor));
	if (length >= 2 * e.delay()) {
		if (zoomed_)
			pageStart_ = NONE;
		zoomed_ = 0;
	} else {
		zoomed_ = pageLength_ = length;
		pageStart_ = t - int64_t(std::clamp((x - v.left()) / v.width(), 0.0, 1.0) * double(length));
	}
	update();
}

void TimelineView::wheelEvent(QWheelEvent *ev)
{
	const QPoint d = ev->angleDelta();
	const bool sideways = std::abs(d.x()) > std::abs(d.y()) || (ev->modifiers() & Qt::ShiftModifier);
	if (!sideways) {
		zoom(std::pow(0.8, d.y() / 120.0), ev->position().x());
	} else if (zoomed_ && !busy()) {
		pageStart_ -= int64_t(double(d.x() ? d.x() : d.y()) / 120 * double(pageLength_) / 8);
		update();
	}
	ev->accept();
}

bool TimelineView::eventFilter(QObject *, QEvent *ev)
{
	const bool was = holdingA_;
	if (ev->type() == QEvent::KeyPress || ev->type() == QEvent::ShortcutOverride) {
		auto *k = static_cast<QKeyEvent *>(ev);
		if (k->key() == Qt::Key_A && !(k->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)))
			holdingA_ = true;
	} else if (ev->type() == QEvent::KeyRelease) {
		auto *k = static_cast<QKeyEvent *>(ev);
		if (k->key() == Qt::Key_A && !k->isAutoRepeat())
			holdingA_ = false;
	} else if (ev->type() == QEvent::ApplicationDeactivate) {
		holdingA_ = false;
	}
	if (was != holdingA_)
		update();
	return false;
}

double TimelineView::xOf(int64_t t) const
{
	const QRectF v = cameras();
	return v.left() + v.width() * double(t - pageStart_) / double(pageLength_);
}

int64_t TimelineView::timeAt(double x) const
{
	const QRectF v = cameras();
	return pageStart_ + int64_t(std::clamp((x - v.left()) / v.width(), 0.0, 1.0) * double(pageLength_));
}

int64_t TimelineView::cutNear(double x) const
{
	int64_t best = NONE;
	double dist = GRAB;
	Engine &e = Engine::get();
	const auto blocks = e.edl().blocks(std::max(pageStart_, e.startedAt()), e.liveEdge());
	for (size_t i = 1; i < blocks.size(); i++) {
		const double d = std::abs(xOf(blocks[i].start) - x);
		if (d < dist) {
			dist = d;
			best = blocks[i].start;
		}
	}
	return best;
}

// The block of the cameras' track under x, without what has gone out of it.
bool TimelineView::blockAt(double x, Block &out) const
{
	Engine &e = Engine::get();
	const int64_t t = timeAt(x);
	for (auto &b : e.edl().blocks(std::max(e.playhead(), e.startedAt()), e.liveEdge()))
		if (t >= b.start && t < b.end) {
			out = b;
			return true;
		}
	return false;
}

// Sound effects that overlap are stacked, so each can still be grabbed.
std::vector<TimelineView::Drawn> TimelineView::drawnClips() const
{
	std::vector<Drawn> out;
	std::vector<double> levels; // where each level is free again
	std::vector<size_t> level;
	auto clips = Engine::get().clips().list();
	std::sort(clips.begin(), clips.end(), [](const ClipInfo &a, const ClipInfo &b) { return a.start < b.start; });
	for (auto &c : clips) {
		const double a = xOf(c.start), b = std::max(a + 8, xOf(c.end));
		const QRectF r = row(c.lane);
		const double in = c.lane == Lane::Footage ? 3 : 1;
		out.push_back({c, QRectF(a, r.top() + in, b - a, r.height() - 2 * in)});
		size_t l = 0;
		if (c.lane == Lane::Effects) {
			while (l < levels.size() && levels[l] > a)
				l++;
			levels.resize(std::max(levels.size(), l + 1));
			levels[l] = b;
		}
		level.push_back(l);
	}
	for (size_t i = 0; i < out.size(); i++)
		if (out[i].clip.lane == Lane::Effects && levels.size() > 1) {
			const double h = (ROW - 2) / double(levels.size());
			out[i].rect.setTop(out[i].rect.top() + h * double(level[i]));
			out[i].rect.setHeight(h);
		}
	return out;
}

bool TimelineView::canFade(const Drawn &d) const
{
	return (d.clip.lane == Lane::Music || d.clip.lane == Lane::Effects) && !d.clip.done && d.rect.width() >= 48 && d.rect.height() >= 16;
}

double TimelineView::fadeX(const Drawn &d, bool in) const
{
	return in ? std::min(xOf(d.clip.start + d.clip.fadeIn) + HANDLE, d.rect.right() - HANDLE)
		  : std::max(xOf(d.clip.end - d.clip.fadeOut) - HANDLE, d.rect.left() + HANDLE);
}

// The top corners fade, the ends trim, anywhere else moves it.
TimelineView::Grip TimelineView::gripAt(const Drawn &d, const QPointF &p) const
{
	if (holdingA_)
		return Grip::Move;
	if (canFade(d) && p.y() < d.rect.top() + 12) {
		if (std::abs(p.x() - fadeX(d, false)) < GRAB)
			return Grip::FadeOut;
		if (std::abs(p.x() - fadeX(d, true)) < GRAB && !d.clip.started)
			return Grip::FadeIn;
	}
	if (d.rect.width() <= 3 * GRAB)
		return Grip::Move;
	return d.rect.right() - p.x() < GRAB                     ? Grip::End
	       : p.x() - d.rect.left() < GRAB && !d.clip.started ? Grip::Start
								 : Grip::Move;
}

const TimelineView::Drawn *TimelineView::hit(const std::vector<Drawn> &clips, const QPointF &p) const
{
	const Drawn *found = nullptr; // the last one is drawn on top
	if (p.x() >= cameras().left())
		for (auto &d : clips)
			if (d.rect.contains(p))
				found = &d;
	return found;
}

// ---- Drawing --------------------------------------------------------------

void TimelineView::paintClips(QPainter &p, const QColor &ink, const QColor &quiet)
{
	const auto clips = drawnClips();
	for (Lane l : LANES) {
		const QRectF r = row(l);
		const bool target = drop_.x() >= 0 && laneAt(drop_.y()) == l;
		p.setPen(ink);
		p.drawText(QRectF(8, r.top() - 2, HEADER - 12, 16), Qt::AlignVCenter | Qt::AlignLeft,
			   l == Lane::Video   ? tr("Videos")
			   : l == Lane::Music ? tr("Music")
					      : tr("Sound effects"));
		p.setPen(QPen(target ? laneColour(l) : quiet, target ? 2 : 1));
		p.setBrush(Qt::NoBrush);
		p.drawRoundedRect(r, 4, 4);
		const bool empty = std::none_of(clips.begin(), clips.end(), [&](const Drawn &d) {
			return d.clip.lane == l && d.rect.right() > r.left() && d.rect.left() < r.right();
		});
		if (empty) {
			p.setPen(quiet);
			p.drawText(r.adjusted(8, 0, -8, 0), Qt::AlignVCenter | Qt::AlignLeft,
				   l == Lane::Video      ? tr("Drop videos here. They cover the cameras.")
				   : l == Lane::Effects  ? tr("Drop sound effects here")
				   : loopName.isEmpty() ? tr("Drop songs here")
							 : tr("Looping: %1").arg(loopName));
		}
	}
	p.save();
	p.setClipRect(QRectF(cameras().left(), 0, cameras().width(), height()));
	for (size_t i = 0; i < clips.size(); i++) {
		const auto &[c, b] = clips[i];
		QColor fill = c.footage ? colour(c.footage->track) : laneColour(c.lane);
		if (c.footage) // hides the camera it covers
			p.fillRect(b, palette().color(QPalette::Window));
		p.setPen(QPen(fill, c.footage ? 2.5 : 1.5));
		fill.setAlphaF(c.done ? 0.2f : c.id == clip_ ? 0.8f : 0.5f);
		p.setBrush(fill);
		p.drawRoundedRect(b, 4, 4);
		QColor grip = ink;
		grip.setAlphaF(0.75f);
		if (canFade(clips[i])) {
			// The shape of the sound: what is above the line is faded away.
			const double in = std::min(xOf(c.start + c.fadeIn), b.right()), out = std::max(xOf(c.end - c.fadeOut), b.left());
			QColor away = palette().color(QPalette::Window);
			away.setAlphaF(0.6f);
			p.setPen(Qt::NoPen);
			p.setBrush(away);
			if (c.fadeIn > 0)
				p.drawPolygon(QPolygonF({b.bottomLeft(), b.topLeft(), QPointF(in, b.top())}));
			if (c.fadeOut > 0)
				p.drawPolygon(QPolygonF({b.bottomRight(), b.topRight(), QPointF(out, b.top())}));
			p.setPen(QPen(grip, 1.5));
			if (c.fadeIn > 0)
				p.drawLine(b.bottomLeft(), QPointF(in, b.top()));
			if (c.fadeOut > 0)
				p.drawLine(QPointF(out, b.top()), b.bottomRight());
		}
		if (!c.done && b.width() > 3 * GRAB) {
			const double tall = std::min(14.0, b.height() - 6);
			p.setPen(Qt::NoPen);
			p.setBrush(grip);
			if (!c.started)
				p.drawRoundedRect(QRectF(b.left() + 2, b.center().y() - tall / 2, 3, tall), 1.5, 1.5);
			p.drawRoundedRect(QRectF(b.right() - 5, b.center().y() - tall / 2, 3, tall), 1.5, 1.5);
		}
		const QString file = QString::fromStdString(c.path);
		const QString name = c.footage ? tr("%1, from %2").arg(file, clockText(c.footage->from - Engine::get().startedAt()))
					       : QFileInfo(file).completeBaseName();
		QRectF text = b.intersected(row(c.lane)).adjusted(9, 0, -8, 0);
		if (text.width() < 30 && c.lane == Lane::Effects) {
			// Too short to write on: beside it, up to the next sound.
			double room = 140;
			for (auto &o : clips)
				if (o.clip.lane == c.lane && o.rect.left() > b.left())
					room = std::min(room, o.rect.left() - b.right() - 8);
			text = QRectF(b.right() + 4, b.top(), room, b.height());
		}
		p.setPen(ink);
		if (text.width() > 16 && b.height() > 12)
			p.drawText(text, Qt::AlignVCenter | Qt::AlignLeft,
				   p.fontMetrics().elidedText(name, Qt::ElideRight, int(text.width())));
		if (canFade(clips[i])) {
			p.setPen(QPen(palette().color(QPalette::Window), 1));
			p.setBrush(ink);
			if (!c.started)
				p.drawEllipse(QPointF(fadeX(clips[i], true), b.top() + 5), 4, 4);
			p.drawEllipse(QPointF(fadeX(clips[i], false), b.top() + 5), 4, 4);
		}
	}
	if (drop_.x() >= cameras().left()) {
		const QRectF r = row(laneAt(drop_.y()));
		p.setPen(QPen(ink, 2));
		p.drawLine(QPointF(drop_.x(), r.top()), QPointF(drop_.x(), r.bottom()));
	}
	p.restore();
}

void TimelineView::paintEvent(QPaintEvent *)
{
	Engine &e = Engine::get();
	QPainter p(this);
	p.setRenderHint(QPainter::Antialiasing);
	if (!e.running())
		return;
	turnPage();
	const QRectF v = cameras();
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
	const double playX = xOf(e.playhead()), liveX = xOf(e.liveEdge());

	p.setPen(ink);
	p.drawText(QRectF(8, v.top(), HEADER - 12, v.height()), Qt::AlignVCenter | Qt::AlignLeft, tr("Cameras"));
	p.setPen(QPen(quiet, 1));
	p.setBrush(Qt::NoBrush);
	p.drawRoundedRect(v, 4, 4);

	auto drawBlock = [&](double x0, double x1, int track, bool fade, double opacity) {
		QRectF b(x0, v.top(), std::max(1.0, x1 - x0), v.height());
		QColor c = colour(track);
		p.setPen(QPen(c, 1.5));
		c.setAlphaF(float(opacity));
		p.setBrush(c);
		p.drawRoundedRect(b.adjusted(1, 0, -1, 0), 4, 4);
		p.setPen(ink);
		const QRectF text = b.intersected(v).adjusted(8, 0, -8, 0);
		if (text.width() > 12)
			p.drawText(text, Qt::AlignVCenter | Qt::AlignLeft,
				   p.fontMetrics().elidedText(name(track), Qt::ElideRight, int(text.width())));
		if (fade) {
			p.setPen(QPen(ink, 1.5));
			p.drawLine(QPointF(x0 - 6, v.top()), QPointF(x0 + 6, v.bottom()));
			p.drawLine(QPointF(x0 + 6, v.top()), QPointF(x0 - 6, v.bottom()));
		}
	};
	p.save();
	p.setClipRect(v);
	const int64_t recorded = std::max(e.startedAt(), pageStart_ - SEC);
	for (auto &b : e.edl().blocks(recorded, e.liveEdge()))
		drawBlock(xOf(b.start), xOf(b.end), b.track, b.fade && b.start > recorded, 0.45);
	if (paintFrom_ != NONE && brush_ >= 0 && mouse_.x() >= 0) {
		const double a = xOf(paintFrom_), b = std::min(mouse_.x(), liveX);
		drawBlock(std::min(a, b), std::max(a, b), brush_, false, 0.8);
	}
	if (carrying_) {
		const double by = mouse_.x() - carryX_;
		drawBlock(xOf(block_.start) + by, xOf(block_.end) + by, block_.track, false, 0.85);
	}
	// Gone out, or too late to change: shaded.
	QColor shade = palette().color(QPalette::Window);
	shade.setAlphaF(0.55f);
	p.fillRect(QRectF(v.left(), v.top(), xOf(e.lockedUntil()) - v.left(), v.height()), shade);
	p.restore();

	paintClips(p, ink, quiet);

	// Ruler: time since the timeline was started.
	const int64_t steps[] = {SEC, 5 * SEC, 10 * SEC, 15 * SEC, 30 * SEC, 60 * SEC, 120 * SEC};
	int64_t step = steps[6];
	for (int64_t s : steps)
		if (v.width() * double(s) / double(pageLength_) > 55) {
			step = s;
			break;
		}
	p.setPen(quiet);
	for (int64_t t = std::max<int64_t>(0, (pageStart_ - e.startedAt()) / step * step);; t += step) {
		const double x = xOf(e.startedAt() + t);
		if (x > v.right())
			break;
		if (x < v.left())
			continue;
		p.drawLine(QPointF(x, RULER - 5), QPointF(x, RULER - 1));
		p.drawText(QRectF(x - 30, 18, 60, 15), Qt::AlignCenter, clockText(t));
	}

	p.setPen(holdingA_ ? ink : quiet);
	p.drawText(QRectF(8, 21, HEADER - 10, 16), Qt::AlignVCenter | Qt::AlignLeft, tr("A + drag: move"));

	// The two moving lines.
	const double bottom = row(Lane::Effects).bottom();
	auto line = [&](double x, const QPen &pen, const QString &label) {
		if (x < v.left() || x > v.right() + 1)
			return;
		p.setPen(pen);
		p.drawLine(QPointF(x, 18), QPointF(x, bottom));
		const double wide = p.fontMetrics().horizontalAdvance(label) + 4;
		p.drawText(QRectF(std::clamp(x - wide / 2, 0.0, width() - wide), 0, wide, 18), Qt::AlignCenter, label);
	};
	line(liveX, QPen(ink, 1.5, Qt::DashLine), tr("Happening now"));
	line(playX, QPen(QColor("#e5484d"), 2), tr("Going out now"));
	if (cursor_ != NONE && cursor_ < std::min(pageStart_, e.rewindLimit()))
		cursor_ = NONE; // long gone
	const double cx = cursor_ == NONE ? -1 : xOf(cursor_);
	if (cx >= v.left() && cx <= v.right()) {
		const QColor blue("#3d9bff");
		p.setPen(QPen(blue, 2));
		p.drawLine(QPointF(cx, 32), QPointF(cx, bottom));
		const QString at = clockText(cursor_ - e.startedAt());
		QRectF tag(0, 17, p.fontMetrics().horizontalAdvance(at) + 12, 17);
		tag.moveCenter(QPointF(cx, tag.center().y()));
		p.setBrush(blue);
		p.drawRoundedRect(tag, 4, 4);
		p.setPen(Qt::black);
		p.drawText(tag, Qt::AlignCenter, at);
	}
	if (mouse_.x() >= v.left() && mouse_.x() <= v.right()) {
		p.setPen(QPen(ink, 1, Qt::DotLine));
		p.drawLine(QPointF(mouse_.x(), RULER), QPointF(mouse_.x(), bottom));
	}
}

// ---- Mouse ----------------------------------------------------------------

void TimelineView::mousePressEvent(QMouseEvent *ev)
{
	Engine &e = Engine::get();
	const double x = ev->position().x();
	if (ev->button() != Qt::LeftButton || !e.running() || x < cameras().left())
		return;
	mouse_ = ev->position();
	pressX_ = x;
	if (mouse_.y() < RULER) {
		scrubbing_ = true;
		pointCursor(x, false);
		return;
	}
	const auto clips = drawnClips();
	if (const Drawn *d = hit(clips, ev->position()); d || !onCameras(mouse_.y())) {
		if (!d || d->clip.done)
			return;
		grip_ = gripAt(*d, mouse_);
		gripX_ = grip_ == Grip::Start   ? x - xOf(d->clip.start)
			 : grip_ == Grip::End     ? x - xOf(d->clip.end)
			 : grip_ == Grip::FadeIn  ? x - xOf(d->clip.start + d->clip.fadeIn)
			 : grip_ == Grip::FadeOut ? x - xOf(d->clip.end - d->clip.fadeOut)
						  : 0;
		clip_ = d->clip.id;
		clipGrab_ = timeAt(x) - d->clip.start;
		return;
	}
	const int64_t cut = holdingA_ ? NONE : cutNear(x);
	if (cut != NONE)
		dragging_ = cut;
	else if (brush_ >= 0 && !holdingA_)
		paintFrom_ = std::min(timeAt(x), e.liveEdge());
	else
		carrying_ = blockAt(x, block_);
	carryX_ = x;
}

void TimelineView::mouseMoveEvent(QMouseEvent *ev)
{
	mouse_ = ev->position();
	Engine &e = Engine::get();
	if (!e.running())
		return;
	if (scrubbing_) {
		pointCursor(mouse_.x(), false);
		return;
	}
	if (pressX_ >= 0 && std::abs(mouse_.x() - pressX_) < 4 && (ev->buttons() & Qt::LeftButton)) {
		update();
		return; // still a click
	}
	if (pressX_ >= 0) {
		pressX_ = -1;
		bool started = false;
		for (auto &c : e.clips().list())
			started = started || (c.id == clip_ && c.started);
		if (started && grip_ == Grip::Move) {
			clip_ = -1;
			emit refused(tr("That one is already playing. Right-click it to stop it, "
					"or drag its right edge to end it sooner."));
		} else if (dragging_ == NONE && paintFrom_ == NONE && clip_ < 0 && !carrying_ && onCameras(mouse_.y())) {
			emit refused(tr("That part has already gone out."));
		}
	}
	const int64_t at = timeAt(mouse_.x());
	if (dragging_ != NONE) {
		const int64_t to = std::min(at, e.liveEdge());
		if (e.edl().moveCut(dragging_, to, e.lockedUntil()))
			dragging_ = to;
	}
	if (clip_ >= 0)
		dragClip(mouse_.x());
	const auto clips = drawnClips();
	if (const Drawn *d = hit(clips, mouse_); mouse_.y() >= RULER && (d || !onCameras(mouse_.y()))) {
		const Grip g = clip_ >= 0 ? grip_ : d && !d->clip.done ? gripAt(*d, mouse_) : Grip::Move;
		setCursor(g == Grip::Start || g == Grip::End ? Qt::SizeHorCursor
			  : g != Grip::Move                    ? Qt::PointingHandCursor
			  : d                                  ? Qt::SizeAllCursor
							       : Qt::ArrowCursor);
		auto seconds = [](int64_t ns) { return QString::number(double(ns) / 1e9, 'f', 1); };
		setToolTip(!d                   ? QString()
			   : g == Grip::FadeIn  ? tr("Fade in: %1 s. Drag to change.").arg(seconds(d->clip.fadeIn))
			   : g == Grip::FadeOut ? tr("Fade out: %1 s. Drag to change.").arg(seconds(d->clip.fadeOut))
						: QString("%1  (%2 s)").arg(QFileInfo(QString::fromStdString(d->clip.path)).fileName(),
									     seconds(d->clip.end - d->clip.start)));
	} else {
		setToolTip({});
		setCursor(dragging_ != NONE || (!holdingA_ && cutNear(mouse_.x()) != NONE) ? Qt::SizeHorCursor
			  : brush_ >= 0 && !holdingA_                                    ? Qt::CrossCursor
			  : onCameras(mouse_.y()) && timeAt(mouse_.x()) > e.playhead() && at < e.liveEdge()
				  ? Qt::SizeAllCursor
				  : Qt::ArrowCursor);
	}
	update();
}

void TimelineView::mouseReleaseEvent(QMouseEvent *ev)
{
	if (ev->button() != Qt::LeftButton)
		return;
	const int64_t from = paintFrom_;
	const bool click = pressX_ >= 0 || scrubbing_, carried = carrying_ && !click;
	pressX_ = -1;
	scrubbing_ = false;
	dragging_ = paintFrom_ = NONE;
	carrying_ = false;
	clip_ = -1;
	grip_ = Grip::Move;
	Engine &e = Engine::get();
	if (click && e.running())
		pointCursor(ev->position().x(), true);
	if (carried && e.running())
		dropBlock(ev->position().x());
	if (click || from == NONE || !e.running())
		return;
	int64_t a = from, b = std::min(timeAt(ev->position().x()), e.liveEdge());
	if (a > b)
		std::swap(a, b);
	if (xOf(b) - xOf(a) < 4) {
		emit refused(tr("Drag across the timeline to say how long the camera should last."));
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

void TimelineView::dragClip(double x)
{
	Engine &e = Engine::get();
	const int64_t locked = e.lockedUntil(), soonest = locked + 50 * MS, at = timeAt(x - gripX_);
	for (auto &c : e.clips().list()) {
		if (c.id != clip_)
			continue;
		if (grip_ == Grip::End)
			e.clips().trim(clip_, std::max(at, soonest), locked);
		else if (grip_ == Grip::Start)
			e.clips().trimStart(clip_, std::max(at, soonest), locked);
		else if (grip_ == Grip::FadeIn)
			e.clips().setFades(clip_, at - c.start, c.fadeOut);
		else if (grip_ == Grip::FadeOut)
			e.clips().setFades(clip_, c.fadeIn, c.end - at);
		else
			e.clips().move(clip_, laneAt(mouse_.y()), std::max(at - clipGrab_, soonest), locked);
	}
}

// Moves the footage in the block to where it was dropped.
void TimelineView::dropBlock(double x)
{
	Engine &e = Engine::get();
	const double scale = double(pageLength_) / cameras().width();
	int64_t by = int64_t((x - carryX_) * scale);
	const int64_t start = std::max(block_.start, e.playhead());
	by = std::max(by, e.lockedUntil() + 100 * MS - start); // dropped too early: as early as it can
	if (!e.moveBlock(block_, by))
		emit refused(tr("That part can't be moved. It is too short, or it has just gone out."));
	update();
}

void TimelineView::cameraMenu(QContextMenuEvent *ev)
{
	Engine &e = Engine::get();
	QMenu menu(this);
	Block b{};
	bool on = false;
	for (auto &k : e.edl().blocks(e.rewindLimit(), e.liveEdge()))
		if (timeAt(ev->pos().x()) >= k.start && timeAt(ev->pos().x()) < k.end) {
			b = k;
			on = true;
		}
	const int64_t t = timeAt(ev->pos().x()), cut = cutNear(ev->pos().x());
	QAction *split = menu.addAction(tr("Split here"));
	split->setEnabled(on && cut == NONE && t > e.lockedUntil());
	QAction *remove = menu.addAction(tr("Remove this cut"));
	remove->setEnabled(cut != NONE);
	std::vector<std::pair<QAction *, int>> others;
	if (on) {
		menu.addSeparator();
		for (auto &k : e.tracks())
			if (k.id != b.track)
				others.push_back({menu.addAction(tr("Then go back and show %1's side of this")
									 .arg(QString::fromStdString(k.name))),
						  k.id});
	}
	QAction *picked = menu.exec(ev->globalPos());
	if (!picked)
		return;
	if (picked == split) {
		Cut same;
		same.track = b.track;
		if (!e.edl().addCut(t, same, e.lockedUntil()))
			emit refused(tr("Too late to change that part, it is already going out."));
	} else if (picked == remove) {
		if (!e.edl().removeCut(cut, e.lockedUntil()))
			emit refused(tr("Too late to remove that cut, it is already going out."));
	}
	for (auto &[action, track] : others)
		if (picked == action && e.addFootage(track, std::max(b.start, e.rewindLimit()), b.end, std::max(b.end, e.lockedUntil() + 100 * MS)) < 0)
			emit refused(tr("That part can't be shown again. It is too short, or it has just gone out."));
	update();
}

void TimelineView::contextMenuEvent(QContextMenuEvent *ev)
{
	Engine &e = Engine::get();
	if (!e.running() || ev->pos().x() < cameras().left())
		return;
	const auto clips = drawnClips();
	const Drawn *d = hit(clips, ev->pos());
	if (!d) {
		if (onCameras(ev->pos().y()))
			cameraMenu(ev);
		return;
	}
	QMenu menu(this);
	const int64_t at = timeAt(ev->pos().x());
	QAction *split = menu.addAction(tr("Split here"));
	split->setEnabled(!d->clip.done && at > e.lockedUntil());
	const bool video = d->clip.lane == Lane::Video || d->clip.footage, playing = d->clip.started && !d->clip.done;
	QAction *remove = menu.addAction(video ? playing ? tr("Stop this part") : tr("Remove this part")
					 : playing ? tr("Stop this sound")
						   : tr("Remove this sound"));
	QAction *keep = video && d->clip.hasSound ? menu.addAction(tr("Keep live sound on under it")) : nullptr;
	if (keep) {
		keep->setCheckable(true);
		keep->setChecked(d->clip.keepLive);
	}
	QAction *back = d->clip.footage && d->clip.footage->moved && !d->clip.started ? menu.addAction(tr("Put it back where it was")) : nullptr;
	QMenu *loudness = menu.addMenu(tr("Volume"));
	for (int percent : {25, 50, 75, 100, 150, 200}) {
		QAction *a = loudness->addAction(QString("%1%").arg(percent));
		a->setData(percent);
		a->setCheckable(true);
		a->setChecked(int(d->clip.volume * 100 + 0.5f) == percent);
	}
	QMenu *fades[2] = {menu.addMenu(tr("Fade in")), menu.addMenu(tr("Fade out"))};
	fades[0]->setEnabled(!d->clip.started);
	for (int out : {0, 1})
		for (int ms : {0, 500, 1000, 2000, 3000, 5000, 10000}) {
			QAction *a = fades[out]->addAction(ms ? tr("%1 seconds").arg(ms / 1000.0) : tr("Off"));
			a->setData(ms);
			a->setCheckable(true);
			a->setChecked((out ? d->clip.fadeOut : d->clip.fadeIn) == ms * MS);
		}
	QAction *picked = menu.exec(ev->globalPos());
	if (picked == split) {
		if (picked && e.splitClip(d->clip.id, at) < 0)
			emit refused(tr("It can't be split there. That is too close to its end, or already going out."));
	} else if (picked && picked->parent() == fades[0])
		e.clips().setFades(d->clip.id, picked->data().toInt() * MS, d->clip.fadeOut);
	else if (picked && picked->parent() == fades[1])
		e.clips().setFades(d->clip.id, d->clip.fadeIn, picked->data().toInt() * MS);
	else if (picked == remove)
		e.clips().remove(d->clip.id);
	else if (picked && picked == back) {
		if (!e.putBack(d->clip.id))
			emit refused(tr("Its old place is already going out, so it can't go back."));
	} else if (picked && picked == keep)
		e.clips().setKeepLive(d->clip.id, keep->isChecked());
	else if (picked)
		e.clips().setVolume(d->clip.id, picked->data().toFloat() / 100);
	update();
}

void TimelineView::leaveEvent(QEvent *)
{
	mouse_ = {-1, -1};
	update();
}

// ---- Files dragged in -----------------------------------------------------

// Always "copy": taking Windows' proposed "move" could delete the original.
static void acceptCopy(QDropEvent *ev)
{
	ev->setDropAction(Qt::CopyAction);
	ev->accept();
}

void TimelineView::dragEnterEvent(QDragEnterEvent *ev)
{
	if (Engine::get().running() && ev->mimeData()->hasUrls())
		acceptCopy(ev);
}

void TimelineView::dragMoveEvent(QDragMoveEvent *ev)
{
	drop_ = ev->position();
	acceptCopy(ev);
	update();
}

void TimelineView::dragLeaveEvent(QDragLeaveEvent *)
{
	drop_ = {-1, -1};
	update();
}

// Several files dropped together play one after the other.
void TimelineView::dropEvent(QDropEvent *ev)
{
	drop_ = {-1, -1};
	acceptCopy(ev);
	Engine &e = Engine::get();
	const QStringList files = filesIn(ev->mimeData());
	blog(LOG_INFO, "[timeline] %d file(s) dropped on the timeline", int(files.size()));
	if (!e.running())
		return;
	if (files.isEmpty()) {
		emit refused(tr("That's a link, not a file on this computer. Download it first, then drop the file."));
		return;
	}
	int64_t t = std::max(timeAt(ev->position().x()), e.lockedUntil() + SEC);
	for (const QString &path : files) {
		int id = e.addClip(path.toStdString(), laneAt(ev->position().y()), t);
		if (id < 0) // a song dropped on the cameras
			id = e.addClip(path.toStdString(), Lane::Music, t);
		if (id < 0) {
			emit refused(tr("OBS can't play \"%1\".").arg(QFileInfo(path).fileName()));
			continue;
		}
		for (auto &c : e.clips().list())
			if (c.id == id)
				t += c.full;
	}
	update();
}

} // namespace tl
