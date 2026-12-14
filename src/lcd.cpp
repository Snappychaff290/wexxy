#include "lcd.h"

#include <QDir>
#include <QFile>
#include <QPainter>
#include <QRegularExpression>

Lcd::Lcd(QQuickItem *parent) : QQuickPaintedItem(parent) {
    setAntialiasing(false);
    connect(&m_timer, &QTimer::timeout, this, &Lcd::step);
}

QString Lcd::animationFor(const QString &mood) {
    static const QHash<QString, QString> animations{
        {"idle", "L1_Tv_128x47"},
        {"listening", "L1_Recording_128x51"},
        {"thinking", "L1_Read_books_128x64"},
        {"working", "L2_Hacking_pc_128x64"},
        {"happy", "L1_Waves_128x50"},
        {"excited", "L1_Furippa1_128x64"},
        {"teaching", "L3_Lab_research_128x54"},
        {"confused", "L1_Procrastinating_128x64"},
        {"worried", "L1_Cry_128x64"},
        {"proud", "L2_Furippa2_128x64"},
        {"sleepy", "L1_Sleep_128x64"},
    };
    return animations.value(mood, "L1_Tv_128x47");
}

Lcd::Animation Lcd::load(const QString &directory) {
    Animation animation;
    QFile meta(directory + "/meta.txt");
    if (!meta.open(QIODevice::ReadOnly))
        return animation;
    const QString text = QString::fromUtf8(meta.readAll());
    const auto value = [&text](const QString &key) {
        const QRegularExpression line("^" + QRegularExpression::escape(key) + ":\\s*(.+?)\\s*$",
                                      QRegularExpression::MultilineOption);
        return line.match(text).captured(1);
    };
    animation.rate = qMax(1, value("Frame rate").toInt());

    QHash<int, QImage> loaded;
    for (const QString &number : value("Frames order").split(' ', Qt::SkipEmptyParts)) {
        const int index = number.toInt();
        if (!loaded.contains(index)) {
            // Shorter animations sit at the bottom of the screen, as they do
            // under the Flipper's status bar. Dark pixels are ink.
            const QImage source = QImage(QString("%1/frame_%2.png").arg(directory).arg(index))
                                      .convertToFormat(QImage::Format_ARGB32);
            QImage screen(Width, Height, QImage::Format_ARGB32_Premultiplied);
            screen.fill(Qt::transparent);
            const int top = Height - source.height();
            for (int y = 0; y < source.height() && y + top < Height; ++y)
                for (int x = 0; x < source.width() && x < Width; ++x) {
                    const QRgb pixel = source.pixel(x, y);
                    if (qAlpha(pixel) > 127 && qGray(pixel) < 128 && y + top >= 0)
                        screen.setPixel(x, y + top, qRgba(0, 0, 0, 255));
                }
            loaded.insert(index, source.isNull() ? QImage() : screen);
        }
        if (!loaded.value(index).isNull())
            animation.frames << loaded.value(index);
    }
    return animation;
}

QJsonObject Lcd::exportAnimations(const QString &directory) {
    QJsonObject index;
    for (const QString mood : {"idle", "listening", "thinking", "working", "happy", "excited",
                               "teaching", "confused", "worried", "proud", "sleepy"}) {
        const QString name = animationFor(mood);
        if (index.contains(name))
            continue;
        const Animation animation = load(":/dolphin/" + name);
        QDir().mkpath(directory + "/" + name);
        for (int i = 0; i < animation.frames.size(); ++i) {
            const QString path = QString("%1/%2/%3.png").arg(directory, name).arg(i);
            if (!QFile::exists(path))
                animation.frames[i].save(path);
        }
        index[name] = QJsonObject{{"frames", int(animation.frames.size())}, {"rate", animation.rate}};
    }
    return index;
}

QImage Lcd::fromScreenFrame(const QByteArray &pixels) {
    QImage screen(Width, Height, QImage::Format_ARGB32_Premultiplied);
    screen.fill(Qt::transparent);
    if (pixels.size() != Width * Height / 8)
        return screen;
    for (int y = 0; y < Height; ++y)
        for (int x = 0; x < Width; ++x)
            if ((quint8(pixels[(y / 8) * Width + x]) >> (y % 8)) & 1)
                screen.setPixel(x, y, qRgba(0, 0, 0, 255));
    return screen;
}

void Lcd::setMood(const QString &mood) {
    if (mood == m_mood)
        return;
    m_mood = mood;
    m_animation = mood.isEmpty() ? Animation() : load(":/dolphin/" + animationFor(mood));
    m_index = 0;
    m_timer.stop();
    if (!m_animation.frames.isEmpty()) {
        m_image = m_animation.frames.first();
        m_timer.start(1000 / m_animation.rate);
    }
    emit moodChanged();
    update();
}

void Lcd::step() {
    if (m_animation.frames.isEmpty())
        return;
    m_index = (m_index + 1) % m_animation.frames.size();
    m_image = m_animation.frames[m_index];
    update();
}

void Lcd::setFrame(const QByteArray &frame) {
    if (frame == m_frame)
        return;
    m_frame = frame;
    if (m_mood.isEmpty())
        m_image = frame.isEmpty() ? QImage() : fromScreenFrame(frame);
    emit frameChanged();
    update();
}

void Lcd::setInk(const QColor &ink) {
    if (ink == m_ink)
        return;
    m_ink = ink;
    emit coloursChanged();
    update();
}

void Lcd::setBacklight(const QColor &backlight) {
    if (backlight == m_backlight)
        return;
    m_backlight = backlight;
    emit coloursChanged();
    update();
}

void Lcd::setLevels(const QVariantList &levels) {
    if (levels == m_levels)
        return;
    m_levels = levels;
    emit levelsChanged();
    update();
}

void Lcd::setCountdown(double countdown) {
    if (countdown == m_countdown)
        return;
    m_countdown = countdown;
    emit levelsChanged();
    update();
}

void Lcd::drawMeter(QImage &screen, const QList<double> &levels, double countdown) {
    const QRgb ink = qRgba(0, 0, 0, 255);
    // Three pixels a bar and one between, the newest at the right edge; a
    // silent bar is still one row tall, so the line of them reads as a
    // microphone that is on.
    const int shown = qMin(32, int(levels.size()));
    for (int i = 0; i < shown; ++i) {
        const double level = qBound(0.0, levels[levels.size() - shown + i], 1.0);
        const int reach = qRound(level * 4), left = Width - (shown - i) * 4;
        for (int y = 4 - reach; y <= 4 + reach; ++y)
            for (int x = left; x < left + 3; ++x)
                screen.setPixel(x, y, ink);
    }
    if (countdown >= 0)
        for (int x = 0; x < qRound(qMin(1.0, countdown) * Width); ++x) {
            screen.setPixel(x, 11, ink);
            screen.setPixel(x, 12, ink);
        }
}

void Lcd::paint(QPainter *painter) {
    painter->fillRect(QRectF(0, 0, width(), height()), m_backlight);
    if (m_image.isNull())
        return;
    // The frames are masks; ink them in the chosen colour.
    QImage inked = m_image;
    if (!m_levels.isEmpty()) {
        QList<double> levels;
        for (const auto &level : m_levels)
            levels << level.toDouble();
        drawMeter(inked, levels, m_countdown);
    }
    QPainter tint(&inked);
    tint.setCompositionMode(QPainter::CompositionMode_SourceIn);
    tint.fillRect(inked.rect(), m_ink);
    tint.end();
    painter->setRenderHint(QPainter::SmoothPixmapTransform, false);
    const int scale = qMax(1, qMin(int(width()) / Width, int(height()) / Height));
    painter->drawImage(QRect((int(width()) - Width * scale) / 2, (int(height()) - Height * scale) / 2,
                             Width * scale, Height * scale), inked);
}
