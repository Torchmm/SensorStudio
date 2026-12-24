#pragma once
#include "source.hpp"
#include <QtCore>

namespace workcache {
using namespace studio;
inline QByteArray digest(const QByteArray &b) {
    return QCryptographicHash::hash(b, QCryptographicHash::Sha256).toHex();
}
// A cache entry belongs to a specific source manifest, never just a basename.
inline QByteArray fingerprint(const Path &path, const vector<Path> &files = {},
                              Cancel cancel = {}) {
    QCryptographicHash h(QCryptographicHash::Sha256);
    h.addData(QByteArray("SensorStudio/index-v4/report-v3/"));
    auto add = [&](const Path &p, bool sample) {
        checkpoint(cancel);
        QFileInfo info(QString::fromStdString(p.u8string()));
        if (!info.exists())
            return false;
        h.addData(info.canonicalFilePath().toUtf8());
        h.addData(QByteArray::number(info.size()) + "/" +
                  QByteArray::number(info.lastModified().toMSecsSinceEpoch()) + "/" +
                  QByteArray::number(info.metadataChangeTime().toMSecsSinceEpoch()));
        std::error_code ec;
        auto t = fs::last_write_time(p, ec);
        if (ec)
            return false;
        h.addData(QByteArray::number(qint64(t.time_since_epoch().count())));
        if (sample && info.isFile()) {
            QFile f(info.filePath());
            if (!f.open(QIODevice::ReadOnly))
                return false;
            auto n = std::min<qint64>(info.size(), 16384);
            for (auto off : {qint64(0), (info.size() - n) / 2, info.size() - n}) {
                if (!f.seek(off))
                    return false;
                auto bytes = f.read(n);
                if (bytes.size() != n)
                    return false;
                h.addData(bytes);
            }
        }
        return true;
    };
    if (!add(path, true))
        return {};
    for (size_t i = 0; i < files.size(); ++i) {
        if (files[i] != path && !add(files[i], files.size() < 32 || i == 0 ||
                                                   i == files.size() / 2 || i + 1 == files.size()))
            return {};
        if (files[i].extension() == ".db3") {
            Path wal = files[i];
            wal += "-wal";
            if (fs::exists(wal) && !add(wal, true))
                return {};
        }
    }
    return h.result().toHex();
}

struct Store {
    QString root;
    static constexpr qint64 cap = 96 * 1024 * 1024;
    QString file(const QByteArray &key) const {
        return root + "/" + QString::fromLatin1(digest(key)) + ".ssc";
    }
    QByteArray read(const QByteArray &key) const {
        QFile f(file(key));
        if (root.isEmpty() || !f.open(QIODevice::ReadOnly) || f.size() < 65 || f.size() > cap + 64)
            return {};
        auto tag = f.read(64), payload = f.read(cap + 1);
        if (payload.size() > cap || tag != digest(key + payload))
            return {};
        return payload;
    }
    bool write(const QByteArray &key, const QByteArray &payload) const {
        if (root.isEmpty() || payload.isEmpty() || payload.size() > cap || !QDir().mkpath(root))
            return false;
        QSaveFile f(file(key));
        if (!f.open(QIODevice::WriteOnly))
            return false;
        if (f.write(digest(key + payload)) != 64 || f.write(payload) != payload.size() ||
            !f.commit())
            return false;
        qint64 used = 0;
        for (auto &entry :
             QDir(root).entryInfoList({"*.ssc"}, QDir::Files | QDir::NoSymLinks, QDir::Time)) {
            used += entry.size();
            if (used > 512ll * 1024 * 1024 && entry.fileName().size() == 68 &&
                entry.absoluteFilePath() != file(key))
                QFile::remove(entry.absoluteFilePath());
        }
        return true;
    }
    bool restoreBag(Source &s, const QByteArray &id) const {
        if (id.isEmpty())
            return false;
        auto payload = read("ros1/lengths-v1/" + id);
        if (payload.isEmpty())
            return false;
        try {
            QDataStream in(payload);
            auto u32 = [&]() {
                quint32 i = 0;
                in >> i;
                require(in.status() == QDataStream::Ok, "index truncated");
                return i;
            };
            auto num = [&]() {
                quint64 i = 0;
                in >> i;
                require(in.status() == QDataStream::Ok, "index truncated");
                return i;
            };
            auto str = [&]() {
                auto n = u32();
                require(n <= 4u << 20 && n <= in.device()->bytesAvailable(), "index string");
                string b(n, 0);
                require(in.readRawData(b.data(), n) == int(n), "index read");
                return b;
            };
            auto length = fs::file_size(s.path);
            auto chunks = u32();
            require(chunks <= payload.size() / 20, "index chunks");
            for (unsigned i = 0; i < chunks; ++i) {
                Source::Chunk c{num(), u32(), u32(), str()};
                require(c.offset <= length && c.stored <= length - c.offset && c.raw <= 512u << 20,
                        "index bounds");
                s.chunks.push_back(std::move(c));
            }
            auto topics = u32();
            require(topics <= 65536, "index topics");
            for (unsigned i = 0; i < topics; ++i) {
                auto name = str(), raw = str(), md5 = str(), def = str();
                auto sources = u32();
                require(sources && sources <= 65536, "index sources");
                for (unsigned j = 0; j < sources; ++j)
                    require(s.add(name, raw, "ros1", md5, def, str()) == i, "index source");
                auto &rows = s.topics.at(i).rows;
                auto count = num();
                require(count <= u64(in.device()->bytesAvailable() / 32), "index row count");
                rows.reserve(count);
                for (u64 r = 0; r < count; ++r) {
                    Locator row{ns(num()), num(), u32(), u32(), ns(num())};
                    require(row.offset < s.chunks.at(row.volume).raw, "index locator");
                    rows.push_back(row);
                }
            }
            if (u32())
                s.warnings.push_back("无索引，已按块只读重建");
            require(in.atEnd(), "index trailing bytes");
            return true;
        } catch (const std::exception &) {
            s.topics.clear();
            s.chunks.clear();
            s.warnings.clear();
            return false;
        }
    }
    void saveBag(const Source &s, const QByteArray &id) const {
        if (id.isEmpty() || s.chunks.empty())
            return;
        qint64 expected = 0;
        for (auto &t : s.topics)
            expected += 32ll * t.rows.size() + t.definition.size();
        if (expected > cap)
            return;
        QByteArray data;
        QDataStream out(&data, QIODevice::WriteOnly);
        auto str = [&](const string &v) {
            out << quint32(v.size());
            out.writeRawData(v.data(), int(v.size()));
        };
        out << quint32(s.chunks.size());
        for (auto &c : s.chunks) {
            out << quint64(c.offset) << quint32(c.stored) << quint32(c.raw);
            str(c.codec);
        }
        out << quint32(s.topics.size());
        for (auto &t : s.topics) {
            str(t.name);
            str(t.original);
            str(t.digest);
            str(t.definition);
            out << quint32(t.sources.size());
            for (auto &v : t.sources)
                str(v.get<string>());
            out << quint64(t.rows.size());
            for (auto &row : t.rows)
                out << quint64(row.record) << quint64(row.offset) << quint32(row.volume)
                    << quint32(row.payloadBytes) << quint64(row.rosHeader);
        }
        out << quint32(!s.warnings.empty());
        if (out.status() == QDataStream::Ok)
            write("ros1/lengths-v1/" + id, data);
    }
};
} // namespace workcache
