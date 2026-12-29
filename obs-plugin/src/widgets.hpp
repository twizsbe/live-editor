// The parts above the timeline: camera previews and the boxes of files.
#pragma once
#include "clips.hpp"
#include "previews.hpp"
#include <QAbstractButton>
#include <QListWidget>

namespace tl {

// A picture with a caption. As a button it picks the camera to paint with.
class PictureBox : public QAbstractButton {
	Q_OBJECT
public:
	explicit PictureBox(QColor colour, QWidget *parent = nullptr);
	void grow(int height, int widest); // may still shrink with the window
	void setPicture(SmallPicturePtr picture, const QString &caption, bool onAir);
	QSize sizeHint() const override { return maximumSize().boundedTo({640, 380}); }
	QSize minimumSizeHint() const override { return {90, 70}; }

protected:
	void paintEvent(QPaintEvent *) override;

private:
	const QColor colour_;
	SmallPicturePtr picture_;
	QString caption_;
	bool onAir_ = false;
};

// Videos or sounds kept ready between streams: drag one onto the timeline, or
// double-click it to play it at this moment.
class SoundBox : public QListWidget {
	Q_OBJECT
public:
	SoundBox(Lane lane, QWidget *parent = nullptr);
	bool add(const QString &path); // false = already there
	QStringList files() const;
	const Lane lane;

signals:
	void changed();
	void dropped(const QStringList &files);
	void play(const QString &path);
	void loop(const QString &path); // empty = stop looping

protected:
	QStringList mimeTypes() const override;
	QMimeData *mimeData(const QList<QListWidgetItem *> &items) const override;
	void dragEnterEvent(QDragEnterEvent *) override;
	void dragMoveEvent(QDragMoveEvent *) override;
	void dropEvent(QDropEvent *) override;
	void contextMenuEvent(QContextMenuEvent *) override;
	void keyPressEvent(QKeyEvent *) override;
	void paintEvent(QPaintEvent *) override;

private:
	void removeSelected();
};

} // namespace tl
