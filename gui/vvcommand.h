// The `vv` command line that reproduces a vvg tab: the file, the component tab,
// the session's region / pileup / tags / GT-stats / contigs options, and the
// tab's filter, sort and visible columns. Qt-only (no widgets) so the headless
// self-test can check it.
#pragma once
#include <QString>
#include <QStringList>

#include "vv/vvcore.hpp"

struct VvCommandSpec {
    QString     path;                 // the file (or dataset directory)
    QString     tab;                  // component tab label; empty = the first tab
    QString     region;               // as typed in the Region box
    QString     index;                // --index: the index when not beside the file
    QString     reference;            // -f: the reference FASTA (a CRAM's, a pileup's)
    bool        ncbi     = false;     // region is NCBI 1-based (--coords NCBI)
    int         slop     = 0;
    bool        pileup   = false;
    QString     tags;                 // BAM aux tags, comma-separated
    QString     types;                // --types COL:TYPE,…
    bool        gtStats  = false;
    bool        contigs  = false;
    bool        text     = false;      // --text
    QString     expand;               // --expand (attributes / INFO, CSQ); empty = none
    bool        perTranscript = false;
    QString     samples;              // --samples layout; empty / "struct" = the default
    QString     matrix;               // --matrix layout; empty / "wide" = the default
    int64_t     slice = -1;           // --slice of an array of 3+ axes; -1 = none
    QString     filter;               // --filter expression, as applied
    QList<QPair<QString, bool>> sort; // (column, descending), first key first; empty = unsorted
    QStringList select;               // --select terms; empty = all columns
    bool        describe = false;     // --describe (the Column tab's command)
    std::vector<int64_t> rows;        // Export Selection: these source rows only
                                      // (Config::row_subset; not on the command line)
};

// POSIX shell quoting: the word unchanged when it is made only of characters
// no shell treats specially, otherwise wrapped in single quotes ('\'' for a
// quote inside).
QString shellQuote(const QString& word);

// "vv [options] FILE", each word shell-quoted.
QString vvCommandLine(const VvCommandSpec& spec);

// The same options as a reader Config (for export_view), so an export writes
// exactly what the copied command would.
Config vvCommandConfig(const VvCommandSpec& spec);
