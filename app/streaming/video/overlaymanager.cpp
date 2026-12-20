#include "overlaymanager.h"
#include "settings/streamingpreferences.h"

#include <QColor>
#include <QFont>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QImage>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QString>
#include <QStringList>

#include <string.h>

using namespace Overlay;

OverlayManager::OverlayManager() :
    m_Renderer(nullptr)
{
    memset(m_Overlays, 0, sizeof(m_Overlays));

    m_Overlays[OverlayType::OverlayDebug].color = {0xFF, 0xFF, 0xFF, 0xFF};
    m_Overlays[OverlayType::OverlayDebug].fontSize = 18;

    m_Overlays[OverlayType::OverlayStatusUpdate].color = {0xFF, 0xFF, 0xFF, 0xFF};
    m_Overlays[OverlayType::OverlayStatusUpdate].fontSize = 18;
}

OverlayManager::~OverlayManager()
{
    for (int i = 0; i < OverlayType::OverlayMax; i++) {
        if (m_Overlays[i].surface != nullptr) {
            SDL_FreeSurface(m_Overlays[i].surface);
        }
    }
}

bool OverlayManager::isOverlayEnabled(OverlayType type)
{
    return m_Overlays[type].enabled;
}

char* OverlayManager::getOverlayText(OverlayType type)
{
    return m_Overlays[type].text;
}

void OverlayManager::updateOverlayText(OverlayType type, const char* text)
{
    SDL_utf8strlcpy(m_Overlays[type].text, text, sizeof(m_Overlays[0].text));
    setOverlayTextUpdated(type);
}

int OverlayManager::getOverlayMaxTextLength()
{
    return sizeof(m_Overlays[0].text);
}

int OverlayManager::getOverlayFontSize(OverlayType type)
{
    return m_Overlays[type].fontSize;
}

SDL_Surface* OverlayManager::getUpdatedOverlaySurface(OverlayType type)
{
    // If a new surface is available, return it. If not, return nullptr.
    // Caller must free the surface on success.
    return (SDL_Surface*)SDL_AtomicSetPtr((void**)&m_Overlays[type].surface, nullptr);
}

void OverlayManager::setOverlayTextUpdated(OverlayType type)
{
    // Only update the overlay state if it's enabled. If it's not enabled,
    // the renderer has already been notified by setOverlayState().
    if (m_Overlays[type].enabled) {
        notifyOverlayUpdated(type);
    }
}

void OverlayManager::setOverlayState(OverlayType type, bool enabled)
{
    bool stateChanged = m_Overlays[type].enabled != enabled;

    m_Overlays[type].enabled = enabled;

    if (stateChanged) {
        if (!enabled) {
            // Set the text to empty string on disable
            m_Overlays[type].text[0] = 0;
        }

        notifyOverlayUpdated(type);
    }
}

SDL_Color OverlayManager::getOverlayColor(OverlayType type)
{
    return m_Overlays[type].color;
}

void OverlayManager::setOverlayRenderer(IOverlayRenderer* renderer)
{
    QWriteLocker lock(&m_OverlayRendererLock);
    m_Renderer = renderer;
}

void OverlayManager::notifyOverlayUpdated(OverlayType type)
{
    QReadLocker lock(&m_OverlayRendererLock);

    if (m_Renderer == nullptr) {
        return;
    }

    SDL_Surface* newSurface = nullptr;
    if (m_Overlays[type].enabled) {
        StreamingPreferences* prefs = StreamingPreferences::get();
        int fontSize = qBound(10, prefs->networkInfoFontSize, 32);
        int backgroundColorAlpha = qBound(0, prefs->networkInfoBackgroundOpacity, 100) * 255 / 100;

        newSurface = RenderTextOutlinedWrapped(m_Overlays[type].text,
                                               fontSize,
                                               m_Overlays[type].color,
                                               {0, 0, 0, 255},
                                               2,
                                               1024,
                                               backgroundColorAlpha);
    }

    // Exchange the old surface with the new one
    SDL_Surface* oldSurface = (SDL_Surface*)SDL_AtomicSetPtr(
        (void**)&m_Overlays[type].surface,
        newSurface);

    // Notify the renderer
    m_Renderer->notifyOverlayUpdated(type);

    // Free the old surface
    if (oldSurface != nullptr) {
        SDL_FreeSurface(oldSurface);
    }

}

SDL_Surface* OverlayManager::RenderTextOutlinedWrapped(const char* text, int fontSize, SDL_Color textColor, SDL_Color outlineColor, int outlineWidth, int wrapWidth, int backgroundColorAlpha) {
    if (text == nullptr || text[0] == '\0') {
        return nullptr;
    }

    // Use the application's UI font so that overlays share its look and can
    // render non-Latin text such as the localized network warning.
    QFont font = QGuiApplication::font();
    font.setPixelSize(fontSize);
    font.setBold(true);

    QFontMetrics metrics(font);
    QStringList lines;
    for (const QString& paragraph : QString::fromUtf8(text).split(QLatin1Char('\n'))) {
        if (paragraph.isEmpty()) {
            lines.append(QString());
            continue;
        }

        int start = 0;
        while (start < paragraph.size()) {
            int length = paragraph.size() - start;
            while (length > 1 && metrics.horizontalAdvance(paragraph.mid(start, length)) > wrapWidth) {
                length--;
            }

            if (start + length < paragraph.size()) {
                // Prefer breaking at a word boundary for space-separated text
                int lastSpace = paragraph.lastIndexOf(QLatin1Char(' '), start + length - 1);
                if (lastSpace >= start) {
                    length = lastSpace - start + 1;
                }
            }

            lines.append(paragraph.mid(start, length));
            start += length;
        }
    }

    const int lineHeight = metrics.lineSpacing();
    int textWidth = 0;
    for (const QString& line : lines) {
        textWidth = qMax(textWidth, metrics.horizontalAdvance(line));
    }

    // Small white text on a rounded, semi-transparent black background
    const int horizontalPadding = 10;
    const int verticalPadding = 5;
    const int edge = outlineWidth + horizontalPadding;
    const int verticalEdge = outlineWidth + verticalPadding;

    QImage image(textWidth + edge * 2,
                 lineHeight * lines.size() + verticalEdge * 2,
                 QImage::Format_ARGB32_Premultiplied);
    if (image.isNull()) {
        return nullptr;
    }
    image.fill(Qt::transparent);

    QPainterPath path;
    int baseline = verticalEdge + metrics.ascent();
    for (const QString& line : lines) {
        path.addText(QPointF(edge, baseline), font, line);
        baseline += lineHeight;
    }

    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing, true);

    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(0, 0, 0, backgroundColorAlpha));
    painter.drawRoundedRect(QRectF(0, 0, image.width(), image.height()), 8, 8);

    // Outline the text so it remains readable over bright video content
    QPen outlinePen(QColor(outlineColor.r, outlineColor.g, outlineColor.b, outlineColor.a));
    outlinePen.setWidthF(outlineWidth * 2.0);
    outlinePen.setJoinStyle(Qt::RoundJoin);
    outlinePen.setCapStyle(Qt::RoundCap);
    painter.strokePath(path, outlinePen);

    painter.fillPath(path, QColor(textColor.r, textColor.g, textColor.b, textColor.a));
    painter.end();

    QImage argbImage = image.convertToFormat(QImage::Format_ARGB32);
    SDL_Surface* surface = SDL_CreateRGBSurfaceWithFormat(0, argbImage.width(), argbImage.height(), 32, SDL_PIXELFORMAT_ARGB8888);
    if (surface == nullptr) {
        return nullptr;
    }

    for (int y = 0; y < argbImage.height(); y++) {
        memcpy((uint8_t*)surface->pixels + y * surface->pitch,
               argbImage.constScanLine(y),
               argbImage.width() * 4);
    }
    return surface;
}
