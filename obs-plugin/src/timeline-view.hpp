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
	int64_t hovered() const; // the moment under the mouse, or NONE
	// The editor's own playhead: a moment still to go out, or NONE.
	int64_t cursor() const { return cursor_; }
	void setCursor(int64_t t);
	// What the mouse asks to see: a moment, and the camera being painted
	// there (-1 = whatever the edit has).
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
	void cursorMoved(int64_t t); // by the mouse

protected:
	void paintEvent(QPaintEvent *) override;
	void resizeEvent(QResizeEvent *) override;
	void mousePressEvent(QMouseEvent *) override;
	void mouseMoveEvent(QMouseEvent *) override;
	void mouseReleaseEvent(QMouseEvent *) override;
	void contextMenuEvent(QContextMenuEvent *) override;
	void leaveEvent(QEvent *) override;
	void dragEnterEvent(QDragEnterEvent *) override;
	void dragMoveEvent(QDragMoveEvent *) override;
	void dragLeaveEvent(QDragLeaveEvent *) override;
	void dropEvent(QDropEvent *) override;

private:
	struct Drawn {
		ClipInfo clip;
		QRectF rect;
	};
	void pointCursor(double x);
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
	bool trimming_ = false;
	int64_t clipGrab_ = 0;     // where in the file it was grabbed
	QPointF mouse_{-1, -1};
	QPointF drop_{-1, -1};     // where a dragged file would land
};

} // namespace tl
