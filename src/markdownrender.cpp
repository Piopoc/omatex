#include "markdownrender.h"

#include <QColor>
#include <QFileInfo>
#include <QRegularExpression>

#include <md4c-html.h>

namespace MarkdownRender {

namespace {

void appendChunk(const MD_CHAR *text, MD_SIZE size, void *userdata) {
    static_cast<QByteArray *>(userdata)->append(text, qsizetype(size));
}

// Theme values land inside a style sheet, so only a real colour gets there.
QString cssColor(const QString &value, const QString &fallback) {
    const QColor color(value);
    return color.isValid() ? color.name(QColor::HexArgb).replace(
                                 QRegularExpression(QStringLiteral("^#ff")), QStringLiteral("#"))
                           : fallback;
}

// The page colour's text at an opacity, as CSS's #rrggbbaa.
QString cssTint(const QString &value, qreal alpha) {
    QColor color(value);
    if (!color.isValid())
        color = QColor(QStringLiteral("#eeeeee"));
    return color.name(QColor::HexRgb)
        + QStringLiteral("%1").arg(qRound(alpha * 255), 2, 16, QLatin1Char('0'));
}

// A family name is the user's to pick, so keep it from closing the string.
QString cssFamily(const QString &family) {
    QString cleaned = family;
    cleaned.remove(QRegularExpression(QStringLiteral("[\"'\\\\<>;{}]")));
    return cleaned.isEmpty() ? QStringLiteral("IBM Plex Mono") : cleaned;
}

} // namespace

QString bodyHtml(const QString &markdown) {
    const QByteArray utf8 = markdown.toUtf8();
    QByteArray html;
    const unsigned parserFlags = MD_DIALECT_GITHUB | MD_FLAG_LATEXMATHSPANS | MD_FLAG_NOHTML;
    if (md_html(utf8.constData(), MD_SIZE(utf8.size()), appendChunk, &html, parserFlags,
                MD_HTML_FLAG_SKIP_UTF8_BOM) != 0)
        return {};
    return QString::fromUtf8(html);
}

QString mathJaxUrl() {
    static const QString path = QStringLiteral("/usr/share/mathjax/tex-svg.js");
    return QFileInfo::exists(path) ? QStringLiteral("file://") + path : QString();
}

QString page(const QString &body, const Style &style, const QString &mathJax) {
    const QString background = cssColor(style.background, QStringLiteral("#101010"));
    const QString foreground = cssColor(style.foreground, QStringLiteral("#eeeeee"));
    const QString accent = cssColor(style.accent, QStringLiteral("#5584aa"));
    const QString panel = cssColor(style.panel, QStringLiteral("#1c1c1c"));
    const QString muted = cssColor(style.muted, QStringLiteral("#909191"));
    const QString math = cssColor(style.math, foreground);
    const QString width = style.columnChars > 0
        ? QString::number(style.columnChars) + QStringLiteral("ch")
        : QStringLiteral("none");

    QString css = QStringLiteral(R"CSS(
:root { color-scheme: light dark; }
html, body { margin: 0; background: %1; color: %2; }
body {
  font-family: "%3", monospace;
  font-size: %4px;
  line-height: 1.6;
  -webkit-font-smoothing: antialiased;
}
main { max-width: %5; margin: 0 auto; padding: 48px 24px 160px; overflow-wrap: break-word; }
h1, h2, h3, h4, h5, h6 { line-height: 1.25; margin: 1.6em 0 0.6em; font-weight: 700; }
h1 { font-size: 1.6em; } h2 { font-size: 1.35em; } h3 { font-size: 1.15em; }
h4, h5, h6 { font-size: 1em; }
h1:first-child, h2:first-child, h3:first-child { margin-top: 0; }
p, ul, ol, blockquote, pre, table { margin: 0 0 1em; }
a { color: %6; }
strong { font-weight: 700; }
blockquote { margin-left: 0; padding-left: 1em; border-left: 3px solid %7; color: %7; font-style: italic; }
code { background: %8; padding: 0.1em 0.3em; border-radius: 4px; font-size: 0.9em; }
pre { background: %8; padding: 0.9em 1.1em; border-radius: 8px; overflow-x: auto; }
pre code { background: none; padding: 0; }
hr { border: none; border-top: 1px solid %7; margin: 2em 0; }
img { max-width: 100%; }
table { border-collapse: collapse; }
th, td { border: 1px solid %7; padding: 0.3em 0.7em; }
th { background: %8; }
ul.task-list, li.task-list-item { list-style: none; }
li.task-list-item input { margin-right: 0.5em; }
x-equation { color: %9; }
x-equation[type="display"] { display: block; text-align: center; margin: 1em 0; overflow-x: auto; }
mjx-container[display="true"] { margin: 0 !important; }
::selection { background: %6; color: %1; }
)CSS")
        .arg(background, foreground, cssFamily(style.fontFamily),
             QString::number(qMax(1, style.fontPixelSize)), width, accent, muted, panel, math);

    // The editor's scroll bar, Qt's Material one: a square 13px thumb on a
    // 1px inset, in the text colour, shown while scrolling or hovered and
    // gone 2.45s after. Chromium cannot fade a scroll bar, so it just goes.
    css += QStringLiteral(R"CSS(
::-webkit-scrollbar { width: 15px; height: 15px; background: transparent; }
::-webkit-scrollbar-track, ::-webkit-scrollbar-corner { background: transparent; }
::-webkit-scrollbar-thumb { background-color: transparent; border: 1px solid transparent; background-clip: padding-box; border-radius: 0; }
html.scroll-active ::-webkit-scrollbar-thumb { background-color: %1; }
html.scroll-active ::-webkit-scrollbar-thumb:hover { background-color: %2; }
html.scroll-active ::-webkit-scrollbar-thumb:active { background-color: %3; }
)CSS").arg(cssTint(foreground, 0.25), cssTint(foreground, 0.5), cssTint(foreground, 0.7));

    // md4c writes each equation's TeX as escaped text inside <x-equation>.
    // MathJax only looks inside elements marked for it, so a \( typed in a
    // paragraph stays text.
    QString script;
    if (!mathJax.isEmpty()) {
        script = QStringLiteral(R"JS(
<script>
function prepareMath(root) {
  for (const el of root.querySelectorAll('x-equation:not(.tex2jax_process)')) {
    const display = el.getAttribute('type') === 'display';
    const tex = el.textContent;
    el.classList.add('tex2jax_process');
    el.textContent = display ? '\\[' + tex + '\\]' : '\\(' + tex + '\\)';
  }
}
window.MathJax = {
  tex: { inlineMath: [['\\(', '\\)']], displayMath: [['\\[', '\\]']] },
  svg: { fontCache: 'global' },
  options: { ignoreHtmlClass: 'tex2jax_ignore', processHtmlClass: 'tex2jax_process',
             enableMenu: false, enableEnrichment: false, enableSpeech: false, enableBraille: false },
  startup: { typeset: false, ready() { MathJax.startup.defaultReady(); typesetAll(); } }
};
function typesetAll() {
  const main = document.querySelector('main');
  prepareMath(main);
  if (window.MathJax && MathJax.typesetPromise)
    MathJax.typesetPromise([main]).catch(() => {});
}
</script>
<script async src="%1"></script>
)JS").arg(mathJax);
    } else {
        script = QStringLiteral("<script>function typesetAll() {}</script>");
    }

    // setBody swaps in a fresh render without reloading the page, so the
    // scroll position and MathJax survive; scrolling is shared with the
    // editor as a fraction of the way down.
    const QString helpers = QStringLiteral(R"JS(
<script>
function setBody(html) {
  const main = document.querySelector('main');
  main.innerHTML = html;
  if (window.MathJax && MathJax.typesetClear) MathJax.typesetClear([main]);
  typesetAll();
}
// Shows the scroll bar while the page moves or the pointer is over its
// strip, as the editor's does.
let scrollIdle = 0;
function showScrollBar() {
  document.documentElement.classList.add('scroll-active');
  clearTimeout(scrollIdle);
  scrollIdle = setTimeout(() => document.documentElement.classList.remove('scroll-active'), 2450);
}
window.addEventListener('scroll', showScrollBar, { passive: true });
window.addEventListener('mousemove', (event) => {
  if (event.clientX >= document.documentElement.clientWidth) showScrollBar();
}, { passive: true });
function scrollFraction() {
  const range = document.documentElement.scrollHeight - window.innerHeight;
  return range > 0 ? window.scrollY / range : 0;
}
function scrollToFraction(f) {
  const range = document.documentElement.scrollHeight - window.innerHeight;
  window.scrollTo(0, Math.max(0, range) * f);
}
</script>
)JS");

    return QStringLiteral("<!DOCTYPE html>\n<html><head><meta charset=\"utf-8\">\n<style>")
        + css + QStringLiteral("</style>") + script + helpers
        + QStringLiteral("</head><body class=\"tex2jax_ignore\"><main>") + body
        + QStringLiteral("</main></body></html>\n");
}

} // namespace MarkdownRender
