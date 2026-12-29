#include "widgets.hpp"
#include "timeline-view.hpp"
#include <QContextMenuEvent>
#include <QDragEnterEvent>
#include <QFileInfo>
#include <QMenu>
#include <QMimeData>
#include <QKeyEvent>
#include <QPainter>

namespace tl {

constexpr int CAPTION = 18;

PictureBox::PictureBox(QColor colour, QWidget *parent) : QAbstractButton(parent), colour_(colour)
{
	setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
}

void PictureBox::grow(int height, int widest)
{
	const int wide = std::min((height - CAPTION) * 16 / 9, widest);
	setMaximumSize(wide, (wide - 4) * 9 / 16 + CAPTION + 2); // as drawn: 2 px of border
	updateGeometry();
}

void PictureBox::setPicture(SmallPicturePtr picture, const QString &caption, bool onAir)
{
	if (picture == picture_ && caption == caption_ && onAir == onAir_)
		return;
	picture_ = std::move(picture);
	caption_ = caption;
	onAir_ = onAir;
	update();
}

void PictureBox::paintEvent(QPaintEvent *)
{
	QPainter p(this);
	p.setRenderHint(QPainter::SmoothPixmapTransform);
	const QRect area = rect().adjusted(2, 2, -2, -CAPTION);
	p.fillRect(area, Qt::black);
	if (picture_) {
		const bool full = !picture_->bgrx.empty();
		const QImage image(full ? picture_->bgrx.data() : reinterpret_cast<const uchar *>(picture_->rgb565.data()),
				   picture_->width, picture_->height, picture_->width * (full ? 4 : 2),
				   full ? QImage::Format_RGB32 : QImage::Format_RGB16);
		QRect r(QPoint(), image.size().scaled(area.size(), Qt::KeepAspectRatio));
		r.moveCenter(area.center());
		p.drawImage(r, image);
	}
	if (isCheckable())
		p.fillRect(QRect(2, height() - CAPTION + 5, 8, 8), colour_);
	const int indent = isCheckable() ? 14 : 2;
	const QRect text(indent, height() - CAPTION, width() - indent, CAPTION);
	p.setPen(palette().color(QPalette::WindowText));
	p.drawText(text, Qt::AlignVCenter | Qt::AlignLeft, p.fontMetrics().elidedText(caption_, Qt::ElideRight, text.width()));
	p.setBrush(Qt::NoBrush);
	if (isChecked()) {
		p.setPen(QPen(colour_, 4));
		p.drawRect(area);
	}
	if (onAir_) {
		p.setPen(QPen(QColor("#e5484d"), 2));
		p.drawRect(rect().adjusted(1, 1, -2, -CAPTION + 1));
		const QString label = tr("ON AIR");
		const QRect tag(area.left(), area.top(), p.fontMetrics().horizontalAdvance(label) + 8, 16);
		p.fillRect(tag, QColor("#e5484d"));
		p.setPen(Qt::white);
		p.drawText(tag, Qt::AlignCenter, label);
	}
}

// ---------------------------------------------------------------------------

SoundBox::SoundBox(Lane l, QWidget *parent) : QListWidget(parent), lane(l)
{
	setObjectName(l == Lane::Video ? "timelineVideos" : l == Lane::Music ? "timelineSongs" : "timelineEffects");
	setSelectionMode(QAbstractItemView::ExtendedSelection);
	setDragDropMode(QAbstractItemView::DragDrop);
	setDefaultDropAction(Qt::CopyAction);
	setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	setTextElideMode(Qt::ElideRight);
	setSortingEnabled(true);
	connect(this, &QListWidget::itemDoubleClicked, this,
		[this](QListWidgetItem *i) { emit play(i->data(Qt::UserRole).toString()); });
}

QStringList SoundBox::files() const
{
	QStringList out;
	for (int i = 0; i < count(); i++)
		out << item(i)->data(Qt::UserRole).toString();
	return out;
}

bool SoundBox::add(const QString &path)
{
	if (files().contains(path))
		return false;
	auto *i = new QListWidgetItem(QFileInfo(path).completeBaseName());
	i->setData(Qt::UserRole, path);
	i->setToolTip(path);
	if (!QFileInfo::exists(path)) {
		// Maybe on a drive that isn't plugged in: keep it, but greyed out.
		i->setFlags(Qt::ItemIsSelectable);
		i->setToolTip(tr("Not found: %1").arg(path));
	}
	addItem(i);
	return true;
}

QStringList SoundBox::mimeTypes() const
{
	return {"text/uri-list"};
}

QMimeData *SoundBox::mimeData(const QList<QListWidgetItem *> &items) const
{
	QList<QUrl> urls;
	for (auto *i : items)
		urls << QUrl::fromLocalFile(i->data(Qt::UserRole).toString());
	auto *data = new QMimeData;
	data->setUrls(urls);
	return data;
}

void SoundBox::dragEnterEvent(QDragEnterEvent *ev)
{
	if (!ev->mimeData()->hasUrls() || ev->source() == this)
		return;
	ev->setDropAction(Qt::CopyAction);
	ev->accept();
}

void SoundBox::dragMoveEvent(QDragMoveEvent *ev)
{
	ev->setDropAction(Qt::CopyAction);
	ev->accept();
}

void SoundBox::dropEvent(QDropEvent *ev)
{
	ev->setDropAction(Qt::CopyAction);
	ev->accept();
	emit dropped(filesIn(ev->mimeData()));
	// From the other box: moved, not doubled.
	if (auto *other = qobject_cast<SoundBox *>(ev->source()); other && other != this)
		other->removeSelected();
}

void SoundBox::removeSelected()
{
	qDeleteAll(selectedItems());
	emit changed();
}

void SoundBox::contextMenuEvent(QContextMenuEvent *ev)
{
	auto *i = itemAt(ev->pos());
	QMenu menu(this);
	QAction *now = i ? menu.addAction(tr("Play at this moment")) : nullptr;
	QAction *background = i && lane == Lane::Music ? menu.addAction(tr("Loop whenever no other song plays")) : nullptr;
	QAction *silence = lane == Lane::Music ? menu.addAction(tr("Stop looping")) : nullptr;
	QAction *remove = i ? menu.addAction(tr("Take out of this box")) : nullptr;
	if (menu.isEmpty())
		return;
	QAction *picked = menu.exec(ev->globalPos());
	if (!picked)
		return;
	if (picked == remove)
		removeSelected();
	else if (picked == silence)
		emit loop({});
	else if (picked == now)
		emit play(i->data(Qt::UserRole).toString());
	else if (picked == background)
		emit loop(i->data(Qt::UserRole).toString());
}

void SoundBox::keyPressEvent(QKeyEvent *ev)
{
	if (ev->key() == Qt::Key_Delete)
		removeSelected();
	else
		QListWidget::keyPressEvent(ev);
}

void SoundBox::paintEvent(QPaintEvent *ev)
{
	QListWidget::paintEvent(ev);
	if (count())
		return;
	QPainter p(viewport());
	p.setPen(palette().color(QPalette::PlaceholderText));
	p.drawText(viewport()->rect().adjusted(6, 6, -6, -6), Qt::AlignCenter | Qt::TextWordWrap,
		   lane == Lane::Video   ? tr("Drop videos here, or press Clip to save what just went out")
		   : lane == Lane::Music ? tr("Drop songs here to keep them ready")
					 : tr("Drop sound effects here to keep them ready"));
}

} // namespace tl
