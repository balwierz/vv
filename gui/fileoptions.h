// FileOptions — the format options of one file open in vvg.
#pragma once

#include "vv/vvcore.hpp"

#include <QJsonObject>
#include <QString>

#include <string>

// The format options of one open file — vv's --region / --coords / --slop /
// --pileup / --tags / --gt-stats / --contigs / --expand / --samples /
// --matrix / --types / --text. Each file has its own: a change re-opens only that
// file's tabs.
struct FileOptions {
    std::string region;
    bool        ncbi = false;           // the region is NCBI 1-based
    int64_t     slop = 0;
    bool        pileup = false;
    std::string tags;
    bool        gtStats = false;
    bool        contigs = false;
    bool        expand = true;          // unpack GFF/GTF attributes, VCF/BCF INFO
    std::string annotation;             // --expand CSQ / ANN: its subfields as columns
    bool        perTranscript = false;  // --per-transcript of that annotation
    std::string samples = "struct";
    std::string matrix = "wide";
    std::string types;                  // --types COL:TYPE,… (CSV / TSV)
    bool        text = false;           // --text: a table found by content, as text
    // --index: the file's index when it is not beside it (one vvg built in
    // its cache). Looked up when the file opens, not kept in the session.
    std::string index;
    // -f: the reference FASTA a CRAM's reads decode against (and a pileup's
    // ref column), when the one it records is missing.
    std::string reference;
    bool operator==(const FileOptions&) const = default;

    // For the session (vvg's settings).
    QJsonObject toJson() const {
        auto q = [](const std::string& s) { return QString::fromStdString(s); };
        return QJsonObject{{QStringLiteral("region"), q(region)}, {QStringLiteral("ncbi"), ncbi},
                           {QStringLiteral("slop"), (double)slop}, {QStringLiteral("pileup"), pileup},
                           {QStringLiteral("tags"), q(tags)}, {QStringLiteral("gtStats"), gtStats},
                           {QStringLiteral("contigs"), contigs}, {QStringLiteral("expand"), expand},
                           {QStringLiteral("samples"), q(samples)}, {QStringLiteral("matrix"), q(matrix)},
                           {QStringLiteral("reference"), q(reference)},
                           {QStringLiteral("annotation"), q(annotation)},
                           {QStringLiteral("perTranscript"), perTranscript},
                           {QStringLiteral("types"), q(types)}, {QStringLiteral("text"), text}};
    }
    static FileOptions fromJson(const QJsonObject& o) {
        FileOptions f;
        auto str = [&](const char* k, const std::string& def) {
            const QJsonValue v = o.value(QLatin1String(k));
            return v.isString() ? v.toString().toStdString() : def;
        };
        f.region  = str("region", f.region);
        f.ncbi    = o.value(QStringLiteral("ncbi")).toBool(f.ncbi);
        f.slop    = (int64_t)o.value(QStringLiteral("slop")).toDouble((double)f.slop);
        f.pileup  = o.value(QStringLiteral("pileup")).toBool(f.pileup);
        f.tags    = str("tags", f.tags);
        f.gtStats = o.value(QStringLiteral("gtStats")).toBool(f.gtStats);
        f.contigs = o.value(QStringLiteral("contigs")).toBool(f.contigs);
        f.expand  = o.value(QStringLiteral("expand")).toBool(f.expand);
        f.annotation = str("annotation", f.annotation);
        f.perTranscript = o.value(QStringLiteral("perTranscript")).toBool(f.perTranscript);
        f.samples = str("samples", f.samples);
        f.matrix  = str("matrix", f.matrix);
        f.reference = str("reference", f.reference);
        f.types   = str("types", f.types);
        f.text    = o.value(QStringLiteral("text")).toBool(f.text);
        return f;
    }

    Config config() const {
        Config c;
        c.region           = region;
        c.coords_one_based = ncbi;
        c.slop             = slop;
        c.pileup           = pileup;
        c.bam_tags         = tags;
        c.gt_stats         = gtStats;
        c.contigs          = contigs;
        c.expand_col       = annotation;
        c.per_transcript   = perTranscript && !annotation.empty();
        c.samples          = samples;
        c.matrix           = matrix;
        c.index_path       = index;
        c.pileup_ref       = reference;
        c.force_text       = text;
        if (!types.empty() && !text) (void)parse_col_types(types, &c.col_types);   // checked when given
        c.on_bad_row       = "skip";       // a viewer shows the file; the footer counts the rest
        return c;
    }
};
