// Writes the icons of the program and of its project files from the SVGs in
// assets/branding: .ico (Windows) and .icns (macOS), every size as PNG,
// YosuVFX.png and the pictures of the installer.
//   make_icons <assets/branding>
// The drawings hold no text, so neither a window system nor fonts are needed.

#include <QBuffer>
#include <QDir>
#include <QImage>
#include <QPainter>
#include <QSvgRenderer>

#include <cstdio>
#include <vector>

namespace {

constexpr int LargestSimple = 48; // up to here lettering is only noise

// Drawn four times as large and scaled down: thin lines keep their weight.
QByteArray png(const QString& simple, const QString& whole, int size) {
    QSvgRenderer svg(size <= LargestSimple ? simple : whole);
    if (!svg.isValid()) {
        return {};
    }
    const int fine = size <= 256 ? 4 * size : size;
    QImage image(fine, fine, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);
    svg.render(&painter);
    painter.end();
    if (fine != size) {
        image = image.scaled(size, size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    }
    QBuffer buffer;
    image.save(&buffer, "PNG");
    return buffer.data();
}

// A picture of the installer in the size it is drawn in.
QByteArray art(const QString& drawing) {
    QSvgRenderer svg(drawing);
    QImage image(svg.defaultSize(), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);
    svg.render(&painter);
    painter.end();
    QBuffer buffer;
    image.save(&buffer, "PNG");
    return buffer.data();
}

template<typename Number>
void little(QByteArray* out, Number value) {
    for (std::size_t byte = 0; byte < sizeof value; ++byte) {
        out->append(static_cast<char>((value >> (8 * byte)) & 0xFF));
    }
}
void big(QByteArray* out, quint32 value) {
    for (int shift = 24; shift >= 0; shift -= 8) {
        out->append(static_cast<char>((value >> shift) & 0xFF));
    }
}

QByteArray ico(const QString& simple, const QString& whole) {
    const std::vector<int> sizes{16, 20, 24, 32, 40, 48, 64, 128, 256};
    QByteArray head;
    QByteArray body;
    little<quint16>(&head, 0);
    little<quint16>(&head, 1);
    little<quint16>(&head, static_cast<quint16>(sizes.size()));
    const quint32 first = 6 + 16 * static_cast<quint32>(sizes.size());
    for (const int size : sizes) {
        const QByteArray picture = png(simple, whole, size);
        head.append(static_cast<char>(size % 256)); // 256 is written as 0
        head.append(static_cast<char>(size % 256));
        head.append(2, '\0');
        little<quint16>(&head, 1);
        little<quint16>(&head, 32);
        little<quint32>(&head, static_cast<quint32>(picture.size()));
        little<quint32>(&head, first + static_cast<quint32>(body.size()));
        body += picture;
    }
    return head + body;
}

QByteArray icns(const QString& simple, const QString& whole) {
    struct Entry {
        const char* type;
        int size;
    };
    QByteArray body;
    for (const Entry& entry : {Entry{"icp4", 16}, Entry{"icp5", 32}, Entry{"ic11", 32}, Entry{"ic12", 64}, Entry{"ic07", 128}, Entry{"ic13", 256},
                               Entry{"ic08", 256}, Entry{"ic14", 512}, Entry{"ic09", 512}, Entry{"ic10", 1024}}) {
        const QByteArray picture = png(simple, whole, entry.size);
        body += entry.type;
        big(&body, static_cast<quint32>(picture.size()) + 8);
        body += picture;
    }
    QByteArray file("icns");
    big(&file, static_cast<quint32>(body.size()) + 8);
    return file + body;
}

bool write(const QString& path, const QByteArray& data) {
    QFile file(path);
    const bool done = file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
    std::printf("%s %lld bytes%s\n", qPrintable(path), static_cast<long long>(data.size()), done ? "" : " FAILED");
    return done;
}

} // namespace

int main(int argc, char* argv[]) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: make_icons <assets/branding>\n");
        return 2;
    }
    const QDir at(QString::fromLocal8Bit(argv[1]));
    const QString logo = at.filePath(QStringLiteral("yosu-vfx-logo.svg"));
    const QString mark = at.filePath(QStringLiteral("yosu-vfx-mark.svg"));
    const QString project = at.filePath(QStringLiteral("yosu-vfx-project.svg"));
    const bool done = write(at.filePath(QStringLiteral("YosuVFX.ico")), ico(mark, logo)) & write(at.filePath(QStringLiteral("YosuVFX.icns")), icns(mark, logo)) &
                      write(at.filePath(QStringLiteral("YosuVFXProject.ico")), ico(project, project)) &
                      write(at.filePath(QStringLiteral("YosuVFXProject.icns")), icns(project, project)) &
                      write(at.filePath(QStringLiteral("YosuVFX.png")), png(mark, logo, 256)) & // window of the installer
                      write(at.filePath(QStringLiteral("installer-side.png")), art(at.filePath(QStringLiteral("installer-side.svg")))) &
                      write(at.filePath(QStringLiteral("installer-top.png")), art(at.filePath(QStringLiteral("installer-top.svg"))));
    return done ? 0 : 1;
}
