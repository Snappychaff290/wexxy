#pragma once

#include <QColor>
#include <QImage>
#include <QJsonObject>
#include <QQuickPaintedItem>
#include <QTimer>

// A Flipper screen: 128x64, one bit per pixel, drawn with hard pixel edges on
// a backlight colour. It either plays the Flipper's own dolphin animation for
// a mood, or shows live frames mirrored from a connected Flipper.
class Lcd : public QQuickPaintedItem {
    Q_OBJECT
    Q_PROPERTY(QString mood READ mood WRITE setMood NOTIFY moodChanged)
    Q_PROPERTY(QByteArray frame READ frame WRITE setFrame NOTIFY frameChanged)
    Q_PROPERTY(QColor ink READ ink WRITE setInk NOTIFY coloursChanged)
    Q_PROPERTY(QColor backlight READ backlight WRITE setBacklight NOTIFY coloursChanged)

public:
    static constexpr int Width = 128, Height = 64;

    struct Animation {
        QList<QImage> frames; // in playing order
        int rate = 2;         // frames per second
    };

    explicit Lcd(QQuickItem *parent = nullptr);

    QString mood() const { return m_mood; }
    QByteArray frame() const { return m_frame; }
    QColor ink() const { return m_ink; }
    QColor backlight() const { return m_backlight; }
    void setMood(const QString &mood);
    void setFrame(const QByteArray &frame);
    void setInk(const QColor &ink);
    void setBacklight(const QColor &backlight);

    void paint(QPainter *painter) override;

    // The firmware animation that stands for a mood.
    static QString animationFor(const QString &mood);
    // Loads an animation's frames and meta.txt from a directory.
    static Animation load(const QString &directory);
    // Writes every mood's animation into `directory` as <animation>/<n>.png,
    // in playing order, black ink on a clear background, for the shell
    // plugin to draw. Returns {animation: {"frames": n, "rate": fps}}.
    static QJsonObject exportAnimations(const QString &directory);
    // A screen frame as the Flipper streams it: 1024 bytes, eight rows per
    // byte, each byte a column of pixels with the top one in bit 0.
    static QImage fromScreenFrame(const QByteArray &pixels);

signals:
    void moodChanged();
    void frameChanged();
    void coloursChanged();

private:
    void step();

    QString m_mood;
    QByteArray m_frame;
    QColor m_ink = QColor("#0e0e10");
    QColor m_backlight = QColor("#FFD60A");
    Animation m_animation;
    int m_index = 0;
    QImage m_image;
    QTimer m_timer;
};
