// file_features / tab_traits: which of vv's format options a file and a tab
// offer, for a viewer that shows only the controls that apply (vvg).
#include "internal.hpp"

#include <filesystem>

namespace {

// `path` without its last extension (`x.bam` -> `x`), for `x.bai`.
std::string drop_ext(const std::string& path) {
    const size_t dot = path.rfind('.');
    const size_t slash = path.find_last_of("/\\");
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) return path;
    return path.substr(0, dot);
}

}  // namespace

// The format_table() row whose extension `name` ends with, the longest such
// (.zarr.zip over .zip-like shorter ones), with .gz where the format reads it.
static const FormatInfo* format_row(const std::string& name) {
    const FormatInfo* best = nullptr;
    size_t best_len = 0;
    for (const FormatInfo& fi : format_table())
        for (const std::string& e : format_extensions(fi))
            if ((fends_ci(name, e) || (fi.gz && fends_ci(name, e + ".gz"))) && e.size() > best_len) {
                best = &fi;
                best_len = e.size();
            }
    return best;
}

FileFeatures file_features(const std::string& path, const std::string& index) {
    FileFeatures f = file_features(path);
    std::error_code ec;
    if (f.region == FileFeatures::Region::NeedsIndex && !index.empty() &&
        std::filesystem::exists(index, ec)) {
        f.region = FileFeatures::Region::Ready;
        f.region_hint.clear();
    }
    return f;
}

FileFeatures file_features(const std::string& path) {
    FileFeatures f;
    // The extension as open_source() reads it: .zst / .zstd / .bz2 / .xz are
    // compression wrappers, .bgz is .gz (dispatch_by_kind in open.cpp).
    std::string det = path;
    for (const char* z : {".zstd", ".zst", ".bz2", ".xz"})
        if (fends_ci(det, z)) { det.resize(det.size() - std::strlen(z)); break; }
    if (fends_ci(det, ".bgz")) det = det.substr(0, det.size() - 4) + ".gz";
    auto ext = [&](std::initializer_list<const char*> exts, bool gz = true) {
        for (const char* e : exts)
            if (fends_ci(det, e) || (gz && fends_ci(det, std::string(e) + ".gz"))) return true;
        return false;
    };
    const bool remote = is_remote_url(path);
    if (const FormatInfo* fi = format_row(remote ? strip_url_query(det) : det)) {
        f.format = fi->name;
        f.family = fi->family;
    }
    std::error_code ec;
    if (!remote && std::filesystem::is_directory(path, ec)) return f;   // a dataset or a Zarr store
    // An index file beside `path`; a remote file is taken to have one (the
    // query reports it when not).
    auto beside = [&](std::initializer_list<std::string> names) {
        if (remote) return true;
        for (const auto& n : names)
            if (std::filesystem::exists(n, ec)) return true;
        return false;
    };
    const std::string stem = drop_ext(path);
    const std::string quoted = "'" + path + "'";

    const bool bam  = fends_ci(path, ".bam");
    const bool cram = fends_ci(path, ".cram");
    const bool sam  = ext({".sam"});
    const bool bcf  = fends_ci(path, ".bcf");
    const bool vcf  = ext({".vcf"});
    const bool paf  = ext({".paf"});
    const bool ivl  = ext({".interval_list", ".psl", ".pslx"});
    const bool gff  = ext({".gff", ".gff3", ".gtf"});
    const bool plink = fends_ci(det, ".bed") && is_plink_bed(path);
    const bool bed  = ext({".bed", ".narrowPeak", ".broadPeak", ".gappedPeak", ".bedGraph", ".bg",
                           ".tagAlign"}) && !plink;
    const bool pile = ext({".pileup", ".mpileup", ".pile"});
    const bool tsv  = ext({".tsv", ".csv"});
    const bool fa   = fastx_ext(path, det, {".fa", ".fasta", ".fna", ".faa", ".ffn", ".frn"});

    if (bam || cram) {
        if (beside({path + ".bai", stem + ".bai", path + ".csi", path + ".crai", stem + ".crai"}))
            f.region = FileFeatures::Region::Ready;
        else {
            f.region = FileFeatures::Region::NeedsIndex;
            f.region_hint = "a region needs an index: samtools index " + quoted;
        }
    } else if (bcf) {
        if (beside({path + ".csi", stem + ".csi", path + ".tbi"})) f.region = FileFeatures::Region::Ready;
        else {
            f.region = FileFeatures::Region::NeedsIndex;
            f.region_hint = "a region needs an index: bcftools index " + quoted;
        }
    } else if (plink) {
        f.region = FileFeatures::Region::Ready;
        f.region_hint = "a region reads the whole .bim";
    } else if (vcf || gff || bed || sam || paf || pile || ivl) {
        // Without a tabix index the reader scans the whole file for the
        // region (region.cpp RegionScanStream).
        f.region = FileFeatures::Region::Ready;
        if (!beside({path + ".tbi", path + ".csi"}))
            f.region_hint = "no tabix index: a region reads the whole file";
    } else if (tsv) {
        // Only a table someone indexed by its coordinates (bgzip + tabix -s
        // -b -e): most CSV / TSV files have none to query.
        if (beside({path + ".tbi", path + ".csi"})) f.region = FileFeatures::Region::Ready;
    } else if (fa) {
        if (beside({path + ".fai"})) f.region = FileFeatures::Region::Ready;
        else {
            f.region = FileFeatures::Region::NeedsIndex;
            f.region_hint = "a region needs an index: samtools faidx " + quoted;
        }
    } else if (ext({".bb", ".bigBed", ".bw", ".bigWig", ".2bit"}, false) || ext({".wig", ".chain"}) ||
               ext({".cool", ".mcool", ".scool", ".lociss"}, false) ||
               ext({".gb", ".gbk", ".gbff", ".genbank", ".embl"})) {
        f.region = FileFeatures::Region::Ready;
    } else if (ext({".parquet", ".pq"}, false)) {
        f.region_by_columns = true;
    }

    f.pileup = bam || cram;
    f.tags = bam || cram || sam || paf;
    f.variants = vcf || bcf || plink;
    if (plink) {
        f.has_samples = true;
        f.format = "PLINK 1 genotypes";
        f.family = "";
        for (const FormatInfo& fi : format_table())
            if (f.format == fi.name) f.family = fi.family;
    }
    if (bam || cram || sam || vcf || bcf) {
        // Header only, quietly: a header warning belongs to the file's own
        // open, not to this probe.
        GenomicHeader h;
        const int level = hts_get_log_level();
        hts_set_log_level(HTS_LOG_OFF);
        const std::string err = read_genomic_header(path, "", &h);
        hts_set_log_level((htsLogLevel)level);
        if (err.empty()) {
            f.contigs = !h.contig_names.empty();
            f.has_samples = f.variants && !h.samples.empty();
            f.annotations = h.annotations;
        }
    }
    f.expand_column = packed_column_for(path);
    if (f.format.empty() || (text_ext(det) && !ext({".log"}))) f.text_table = looks_like_tab_table(path);
    return f;
}

TabTraits tab_traits(const TabularSource& src) {
    TabTraits t;
    t.matrix_tab = src.is_matrix_tab();
    t.slices = src.has_slices();
    t.slice = src.slice();
    t.cells_in_full = src.show_cells_in_full();
    t.alphabet = src.sequence_alphabet();
    t.embedding = is_embedding_tab(src.tab_label());
    if (auto sch = src.schema()) t.coord_columns = has_genomic_coord_columns(*sch);
    return t;
}

LocusColumns locus_columns(const arrow::Schema& schema, const std::string& format) {
    LocusColumns l;
    auto find = [&](std::initializer_list<const char*> names) {
        for (const char* n : names)
            if (int i = schema.GetFieldIndex(n); i >= 0) return i;
        return -1;
    };
    l.chrom = find({"Chr", "chrom", "Chrom", "CHROM", "#CHROM", "chr", "Chromosome", "chromosome",
                    "RNAME", "seqname", "seqid", "contig", "tname", "tName", "seqnames"});
    l.start = find({"[Beg", "start", "Start", "chromStart", "POS", "pos", "Position", "position",
                    "begin", "Begin", "tstart", "tStart", "txStart"});
    l.end   = find({"End)", "end", "End", "chromEnd", "stop", "Stop", "chromStop", "tend", "tEnd", "txEnd"});
    static const char* const kOneBased[] = {"VCF", "BCF", "BAM / CRAM alignments", "SAM alignments (text)",
                                            "GFF / GFF3 / GTF", "samtools mpileup", "GenBank / EMBL", "Picard interval list"};
    for (const char* f : kOneBased) if (format == f) l.one_based = true;
    if (l.end < 0) {
        if (format == "VCF" || format == "BCF") l.length_from = find({"REF"});
        else if (format == "BAM / CRAM alignments" || format == "SAM alignments (text)") l.length_from = find({"SEQ"});
    }
    return l;
}
