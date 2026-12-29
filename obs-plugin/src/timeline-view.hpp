// The drawn timeline: the cameras' blocks, a track of videos above them, and
// music and sound effects below. The clips stay where they are and the red line moves over them;
// when it runs out of room the page turns. The blue line is the editor's own.
#pragma once
#include "clips.hpp"
#include "edl.hpp"
#include <QColor>
#include <QWidget>
#include <string>

class QMimeData;
class QSlider;
class QToolButton;

namespace tl {

QString clockText(int64_t ns);
// The files in a drag, including those in dragged folders.
QStringList filesIn(const QMimeData *data);

class TimelineView : public QWidget {
	Q_OBJECT
public:
	explicit TimelineView(QWidget *parent = nullptr);
	QSize sizeHint() const override { return {900, 240}; }
	QSize minimumSizeHint() const override { return {480, 197}; }
	int brush() const { return brush_; }
	void setBrush(int track);
	// The editor's own playhead: a moment still to go out, or NONE.
	int64_t cursor() const { return cursor_; }
	void placeCursor(int64_t t); // not "setCursor": that is the mouse pointer's shape
	void follow(int64_t t) { cursor_ = t; } // while it plays
	// The moment a camera is being painted up to, or NONE.
	int64_t lookingAt(int &track) const;
	void newPage();
	std::string transition; // for new cuts
	int64_t duration = 0;
	QString loopName;
	QSlider *videoVolume, *musicVolume, *effectsVolume;
	static QColor colour(int track);

signals:
	void brushChanged(int track);
	void refused(const QString &why);
	void cursorMoved(int64_t t, bool done); // by the mouse; done = it let go

protected:
	void paintEvent(QPaintEvent *) override;
	void resizeEvent(QResizeEvent *) override;
	void mousePressEvent(QMouseEvent *) override;
	void mouseMoveEvent(QMouseEvent *) override;
	void mouseReleaseEvent(QMouseEvent *) override;
	void contextMenuEvent(QContextMenuEvent *) override;
	void leaveEvent(QEvent *) override;
	void wheelEvent(QWheelEvent *) override;
	bool eventFilter(QObject *, QEvent *) override;
	void dragEnterEvent(QDragEnterEvent *) override;
	void dragMoveEvent(QDragMoveEvent *) override;
	void dragLeaveEvent(QDragLeaveEvent *) override;
	void dropEvent(QDropEvent *) override;

private:
	struct Drawn {
		ClipInfo clip;
		QRectF rect;
	};
	enum class Grip { Move, Start, End, FadeIn, FadeOut };
	Grip gripAt(const Drawn &d, const QPointF &p) const;
	double fadeX(const Drawn &d, bool in) const; // where its handle is
	bool canFade(const Drawn &d) const;
	void dragClip(double x);
	void zoom(double factor, double x);
	void pointCursor(double x, bool done);
	void turnPage();
	bool busy() const { return scrubbing_ || carrying_ || dragging_ != NONE || paintFrom_ != NONE || clip_ >= 0; }
	double xOf(int64_t t) const;
	int64_t timeAt(double x) const;
	int64_t cutNear(double x) const; // NONE = none
	QRectF cameras() const;
	QRectF row(Lane lane) const;
	bool blockAt(double x, Block &out) const;
	void dropBlock(double x);
	void cameraMenu(QContextMenuEvent *ev);
	Lane laneAt(double y) const;
	bool onCameras(double y) const;
	std::vector<Drawn> drawnClips() const;
	const Drawn *hit(const std::vector<Drawn> &clips, const QPointF &p) const;
	void paintClips(QPainter &p, const QColor &ink, const QColor &quiet);

	int64_t pageStart_ = NONE, pageLength_ = 1;
	int64_t zoomed_ = 0;       // length shown, 0 = everything
	QToolButton *zoomIn_, *zoomOut_;
	bool holdingA_ = false;    // drags whatever is under the mouse
	int brush_ = -1;           // scene being painted, -1 = none
	int64_t cursor_ = NONE;
	bool scrubbing_ = false;   // dragging the blue line
	double pressX_ = -1;       // until the mouse moves enough to be a drag
	int64_t dragging_ = NONE;  // cut being moved
	int64_t paintFrom_ = NONE; // start of the range being painted
	bool carrying_ = false;    // dragging a block of the cameras
	Block block_{};
	double carryX_ = 0;        // where it was grabbed
	int clip_ = -1;            // file being moved or trimmed, -1 = none
	Grip grip_ = Grip::Move;
	int64_t clipGrab_ = 0;     // where in the file it was grabbed
	double gripX_ = 0;         // how far beside the edge or handle
	QPointF mouse_{-1, -1};
	QPointF drop_{-1, -1};     // where a dragged file would land
};

} // namespace tl
