// The drawn timeline: the cameras' blocks with a music and a sound effects
// track below. The clips stay where they are and the red line moves over them;
// when it runs out of room the page turns.
#pragma once
#include "clips.hpp"
#include <QColor>
#include <QWidget>
#include <string>

class QMimeData;
class QSlider;

namespace tl {

constexpr int64_t NONE = INT64_MIN;

QString clockText(int64_t ns);
// The sound files in a drag, including those in dragged folders.
QStringList filesIn(const QMimeData *data);

class TimelineView : public QWidget {
	Q_OBJECT
public:
	explicit TimelineView(QWidget *parent = nullptr);
	QSize sizeHint() const override { return {900, 200}; }
	QSize minimumSizeHint() const override { return {480, 170}; }
	int brush() const { return brush_; }
	void setBrush(int track);
	int64_t hovered() const; // the moment under the mouse, or NONE
	void newPage();
	std::string transition; // for new cuts
	int64_t duration = 0;
	QString loopName;
	QSlider *musicVolume, *effectsVolume;
	static QColor colour(int track);

signals:
	void brushChanged(int track);
	void refused(const QString &why);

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
	void turnPage();
	bool busy() const { return dragging_ != NONE || paintFrom_ != NONE || clip_ >= 0; }
	double xOf(int64_t t) const;
	int64_t timeAt(double x) const;
	int64_t cutNear(double x) const; // NONE = none
	QRectF video() const;
	QRectF row(Lane lane) const;
	Lane laneAt(double y) const;
	std::vector<Drawn> drawnClips() const;
	const Drawn *hit(const std::vector<Drawn> &clips, const QPointF &p) const;
	void paintSounds(QPainter &p, const QColor &ink, const QColor &quiet);

	int64_t pageStart_ = NONE, pageLength_ = 1;
	int brush_ = -1;           // scene being painted, -1 = none
	int64_t dragging_ = NONE;  // cut being moved
	int64_t paintFrom_ = NONE; // start of the range being painted
	int clip_ = -1;            // sound being moved or trimmed, -1 = none
	bool trimming_ = false;
	int64_t clipGrab_ = 0;     // where in the sound it was grabbed
	QPointF mouse_{-1, -1};
	QPointF drop_{-1, -1};     // where a dragged file would land
};

} // namespace tl
