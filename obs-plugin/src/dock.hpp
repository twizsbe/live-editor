// The timeline panel along the bottom of the OBS window.
#pragma once
#include "clips.hpp"
#include <QColor>
#include <QTimer>
#include <QWidget>
#include <string>
#include <vector>

class QComboBox;
class QHBoxLayout;
class QLabel;
class QListWidget;
class QPushButton;
class QSlider;
class QSpinBox;
class QStackedWidget;

namespace tl {

// The drawn part: blocks between "going out now" and "happening now".
class TimelineView : public QWidget {
	Q_OBJECT
public:
	explicit TimelineView(QWidget *parent = nullptr);
	QSize sizeHint() const override { return {700, 170}; }
	QSize minimumSizeHint() const override { return {320, 150}; }
	int brush() const { return brush_; }
	void setBrush(int track);
	std::string transition;    // for new cuts
	int64_t duration = 0;
	QString musicName;
	static QColor colour(int track);

signals:
	void brushChanged(int track);
	void refused(const QString &why);

protected:
	void paintEvent(QPaintEvent *) override;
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
	struct Window {
		int64_t start, end;
	};
	Window window() const;
	double xOf(int64_t t, const Window &w) const;
	int64_t timeAt(double x, const Window &w) const;
	int64_t cutNear(double x, const Window &w) const; // INT64_MIN = none
	QRectF lane() const;
	QRectF audioRow() const;
	QRectF clipRect(const ClipInfo &c, const Window &w) const;
	int clipAt(const QPointF &p, const Window &w) const; // -1 = none

	int brush_ = -1;                      // scene being painted, -1 = none
	int64_t dragging_ = INT64_MIN;        // cut being moved
	int64_t paintFrom_ = INT64_MIN;       // start of the range being painted
	int clip_ = -1;                       // sound being moved, -1 = none
	int64_t clipGrab_ = 0;                // where in the sound it was grabbed
	double mouseX_ = -1;
	double dropX_ = -1;                   // where a dragged file would land
};

class Dock : public QWidget {
	Q_OBJECT
public:
	explicit Dock(QWidget *parent = nullptr);
	void refreshScenes();
	void refreshTransitions();
	void load();
	void save();

protected:
	void dragEnterEvent(QDragEnterEvent *) override;
	void dropEvent(QDropEvent *) override;

public slots:
	void start();
	void stop();
	void askStop();

private:
	void tick();
	void showRunning(bool running);
	void rebuildSceneButtons();
	void applyTransition();
	void placeAtBottom();
	void rememberTicks();
	void pickMusic(const QString &path);
	void say(const QString &text);

	QStackedWidget *pages_;
	QListWidget *scenes_;
	QSpinBox *delay_;
	QPushButton *start_;
	QHBoxLayout *sceneButtons_;
	QComboBox *transitions_;
	QSpinBox *fadeMs_;
	QPushButton *music_;
	QSlider *volume_;
	QLabel *status_;
	TimelineView *view_;
	QTimer timer_;
	QString musicPath_;
	QStringList savedScenes_;
	int64_t messageUntil_ = 0;
	bool placed_ = false;
};

} // namespace tl
