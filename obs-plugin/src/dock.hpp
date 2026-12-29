// The timeline panel along the bottom of the OBS window.
#pragma once
#include "clips.hpp"
#include <QTimer>
#include <QWidget>
#include <vector>

class QComboBox;
class QHBoxLayout;
class QLabel;
class QListWidget;
class QPushButton;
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
	void refreshScenes();
	void refreshTransitions();
	void load();
	void save();

protected:
	void dragEnterEvent(QDragEnterEvent *) override;
	void dropEvent(QDropEvent *) override;
	void resizeEvent(QResizeEvent *) override;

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
	void showPictures();
	void sizePictures();
	SoundBox *addSoundBox(QHBoxLayout *row, Lane lane, const QString &title);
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
	SoundBox *songs_, *effects_;
	QComboBox *transitions_;
	QSpinBox *fadeMs_;
	QLabel *status_;
	TimelineView *view_;
	QTimer timer_;
	QString musicPath_;
	QStringList savedScenes_;
	int64_t messageUntil_ = 0;
	bool placed_ = false;
};

} // namespace tl
