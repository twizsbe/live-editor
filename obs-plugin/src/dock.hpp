// The timeline panel along the bottom of the OBS window.
#pragma once
#include "clips.hpp"
#include "previews.hpp"
#include <QPointer>
#include <QTimer>
#include <QWidget>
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

class PictureBox;
class SoundBox;
class TimelineView;

class Dock : public QWidget {
	Q_OBJECT
public:
	explicit Dock(QWidget *parent = nullptr);
	PictureBox *monitor() const { return monitor_; } // a panel of its own
	void refreshScenes();
	void refreshTransitions();
	void load();
	void save();

protected:
	void dragEnterEvent(QDragEnterEvent *) override;
	void dropEvent(QDropEvent *) override;
	void resizeEvent(QResizeEvent *) override;

public slots:
	void playOrPause();
	void start();
	void stop();
	void askStop();

private:
	void tick();
	void showRunning(bool running);
	void rebuildSceneButtons();
	void applyTransition();
	void placeAtBottom();
	void placeMonitor();
	void showMonitor();
	bool waitForPicture();
	void countPicture(const SmallPicturePtr &p);
	void rememberTicks();
	void pickMusic(const QString &path);
	void showPictures();
	void sizePictures();
	SoundBox *addSoundBox(QHBoxLayout *row, Lane lane, const QString &title);
	void saveClip();
	void showNextVideo(const ClipInfo &video);
	void keep(const QStringList &files, SoundBox *box);
	void playNow(const QString &path, Lane lane);
	void say(const QString &text);

	QStackedWidget *pages_;
	QListWidget *scenes_;
	QSpinBox *delay_;
	QPushButton *start_;
	QHBoxLayout *cameras_;
	struct Camera {
		int id;
		QString name;
		PictureBox *box;
	};
	std::vector<Camera> boxes_;
	PictureBox *next_;
	int nextVideo_ = -1; // whose first picture this is
	SmallPicturePtr nextVideoPicture_;
	QPointer<PictureBox> monitor_;
	QPushButton *play_;
	QComboBox *hear_;
	QSlider *loudness_;
	SoundBox *videos_, *songs_, *effects_;
	QComboBox *transitions_;
	QSpinBox *fadeMs_;
	QLabel *status_;
	TimelineView *view_;
	QTimer timer_, playTimer_; // the second runs only while the blue line plays
	QString musicPath_;
	QStringList savedScenes_;
	int64_t messageUntil_ = 0, missingSince_ = 0;
	bool playOn_ = false; // after the blue line is let go
	int plays_ = 0;
	SmallPicturePtr shown_;
	int shownCount_ = 0;
	int64_t firstShown_ = 0, lastShown_ = 0, longestWait_ = 0;
	bool placed_ = false, monitorPlaced_ = false;
};

} // namespace tl
