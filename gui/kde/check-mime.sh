#!/usr/bin/env bash
# Validate the shared-mime-info package (vv-formats.xml) and the MIME lists of
# the .desktop entry, the Dolphin thumbnailer and the KFileMetaData extractor.
#
#   gui/kde/check-mime.sh <path/to/vvkdetest>
#
# Builds a private MIME database the way a package install does — the system's
# shared-mime-info packages plus vv-formats.xml compiled into ONE database —
# and points Qt at it alone. (A separate database layered over the system one
# is not equivalent: Qt 6.4 settles a glob tie across two databases without
# consulting the other's magic, so a vCard named .vcf resolved to text/x-vcf
# there while a real install resolves it to text/vcard.) Then checks:
#   1. real files resolve to the expected type by name + content, including the
#      glob collisions with text/vcard (*.vcf) and application/x-amipro (*.sam);
#   2. every type the .desktop entry, thumbnailer or extractor lists is known,
#      except the third-party names in $thirdparty, defined by other packages
#      (RKWard's application/rdata) and listed so vv stays in "Open with" where
#      their definition wins a glob tie;
#   3. the thumbnailer lists its types where KF6 reads them (KPlugin.MimeTypes),
#      the thumbnailer and extractor list only types the .desktop entry lists,
#      the extractor's .json and .cpp lists agree, and neither plugin handles
#      CRAM (decoding may fetch the reference over the network) or FASTA (a
#      first record can be a whole chromosome).
set -euo pipefail

vvkdetest=$1
here=$(cd "$(dirname "$0")" && pwd)
data=$(cd "$here/../../tests/data" && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

mkdir -p "$tmp/share/mime/packages" "$tmp/home"
sysmime=/usr/share/mime/packages
[[ -f $sysmime/freedesktop.org.xml ]] || { echo "check-mime: $sysmime/freedesktop.org.xml missing (install shared-mime-info)"; exit 1; }
cp "$sysmime"/*.xml "$tmp/share/mime/packages/"
cp "$here/vv-formats.xml" "$tmp/share/mime/packages/"
update-mime-database "$tmp/share/mime" >/dev/null 2>&1
export XDG_DATA_HOME="$tmp/home"      # no mime/ here
export XDG_DATA_DIRS="$tmp/share"
export QT_QPA_PLATFORM=offscreen

fail=0
f=$tmp/files
mkdir -p "$f"
printf 'BEGIN:VCARD\r\nVERSION:3.0\r\nFN:Jane Doe\r\nEND:VCARD\r\n' > "$f/contact.vcf"
printf '@HD\tVN:1.6\n@SQ\tSN:chr1\tLN:100\nr1\t0\tchr1\t1\t60\t4M\t*\t0\t0\tACGT\tIIII\n' > "$f/aln.sam"
printf 'r1\t0\tchr1\t1\t60\t4M\t*\t0\t0\tACGT\tIIII\n' > "$f/noheader.sam"
printf '##gff-version 3\nchr1\tsrc\tgene\t1\t100\t.\t+\t.\tID=g1\n' > "$f/genes.gff3"
printf '##gff-version 3\nchr1\tsrc\tgene\t1\t100\t.\t+\t.\tID=g1\n' | gzip > "$f/genes.gff3.gz"
printf '%%%%MatrixMarket matrix coordinate integer general\n2 2 1\n1 1 5\n' > "$f/matrix.mtx"
gzip -c "$f/matrix.mtx" > "$f/matrix.mtx.gz"
printf 'chr1\t0\t10\t1.5\n' > "$f/signal.bg"
cp "$data/tiny.vcf" "$f/variants-no-extension"
printf 'track type=wiggle_0\nfixedStep chrom=chr1 start=1 step=1\n0.5\n' > "$f/signal.wig"
gzip -c "$f/signal.wig" > "$f/signal.wig.gz"
printf 'q1\ts1\t98.5\t100\t1\t0\t1\t100\t1\t100\t1e-50\t180\n' > "$f/hits.m8"
gzip -c "$f/hits.m8" > "$f/hits.m8.gz"
cp "$data/tiny.gb" "$f/plasmid.gbff"
cp "$data/tiny.sto" "$f/family.stk"      # *.stk is also audio/x-mod's: the magic decides
gzip -c "$data/tiny.gb" > "$f/plasmid.gbff.gz"
gzip -c "$data/tiny.embl" > "$f/tiny.embl.gz"
printf 'xxxxxxxxDUCK\0\0\0\0' > "$f/warehouse.db"

expect=(
  "$f/contact.vcf"              text/vcard
  "$data/tiny.vcf"              text/x-vcf
  "$f/variants-no-extension"    text/x-vcf
  "$data/tiny.vcf.gz"           application/x-compressed-vcf
  "$data/tiny.bcf"              application/x-bcf
  "$data/tiny.bam"              application/x-bam
  "$data/tiny.cram"             application/x-cram
  "$f/aln.sam"                  text/x-sam
  "$f/noheader.sam"             text/x-sam
  "$data/tiny.paf"              text/x-paf
  "$data/tiny.paf.gz"           application/x-compressed-paf
  "$data/tiny.mpileup"          text/x-mpileup
  "$data/tiny.mpileup.gz"       application/x-compressed-mpileup
  "$data/tiny.bed"              text/x-bed
  "$data/tiny.bed.gz"           application/x-compressed-bed
  "$data/tiny.narrowPeak"       text/x-bed
  "$data/tiny.broadPeak"        text/x-bed
  "$data/tiny.bedGraph"         text/x-bedgraph
  "$f/signal.bg"                text/x-bedgraph
  "$f/genes.gff3"               text/x-gff
  "$f/genes.gff3.gz"            application/x-compressed-gff
  "$data/tiny.gtf"              text/x-gtf
  "$data/tiny.bw"               application/x-bigwig
  "$data/tiny.bb"               application/x-bigbed
  "$data/tiny.fa"               text/x-fasta
  "$data/tiny.fa.gz"            application/x-compressed-fasta
  "$data/tiny.fq"               text/x-fastq
  "$data/tiny.fq.gz"            application/x-compressed-fastq
  "$data/tiny.2bit"             application/x-2bit
  "$f/matrix.mtx"               text/x-matrix-market
  "$f/matrix.mtx.gz"            application/x-compressed-matrix-market
  "$data/tiny.parquet"          application/vnd.apache.parquet
  "$data/tiny.cool"             application/x-cooler
  "$data/tiny.mcool"            application/x-cooler
  "$data/tiny.scool"            application/x-cooler
  "$data/tiny.h5mu"             application/x-hdf5
  "$data/tiny.zarr.zip"         application/x-zarr+zip
  "$f/signal.wig"               text/x-wiggle
  "$f/signal.wig.gz"            application/x-compressed-wiggle
  "$f/hits.m8"                  text/x-blast-tabular
  "$f/hits.m8.gz"               application/x-compressed-blast-tabular
  "$data/tiny.interval_list"    text/x-interval-list
  "$data/tiny.psl"              text/x-psl
  "$data/tiny.chain"            text/x-chain
  "$data/tiny.chain.gz"         application/x-compressed-chain
  "$data/tiny.fcs"              application/vnd.isac.fcs
  "$data/tiny.gb"               text/x-genbank
  "$f/plasmid.gbff"             text/x-genbank
  "$f/plasmid.gbff.gz"          application/x-compressed-genbank
  "$data/tiny.embl"             text/x-embl
  "$data/tiny.sto"              text/x-stockholm
  "$f/family.stk"               text/x-stockholm
  "$data/tiny.aln"              text/x-clustal
  "$data/tiny.phy"              text/x-phylip
  "$data/tiny.nex"              text/x-nexus
  "$data/tiny.msf"              text/x-msf
  "$data/tiny.a3m"              text/x-a3m
  "$data/tiny.afa"              text/x-aligned-fasta
  "$f/tiny.embl.gz"             application/x-compressed-embl
  "$data/tiny.pod5"             application/x-pod5
  "$data/tiny.rds"              application/x-r-data
  "$data/tiny.xz.rds"           application/x-r-data
  "$data/tiny.RData"            "application/x-r-data|application/rdata"
  "$f/warehouse.db"             application/x-duckdb
)
files=()
for (( i = 0; i < ${#expect[@]}; i += 2 )); do files+=("${expect[i]}"); done
mapfile -t got < <("$vvkdetest" --mime "${files[@]}" | cut -f2)
for (( i = 0; i < ${#expect[@]}; i += 2 )); do
  want=${expect[i+1]} have=${got[i/2]:-}
  if [[ "|$want|" != *"|$have|"* ]]; then
    echo "FAIL: $(basename "${expect[i]}") resolves to '$have', expected '$want'"
    fail=1
  fi
done

# The MIME lists of the three consumers.
desktop=$(sed -n 's/^MimeType=//p' "$here/org.vv.Viewer.desktop" | tr ';' '\n' | sed '/^$/d' | sort)
# A KF6 thumbnailer's types are KPlugin.MimeTypes: KIO's PreviewJob reads
# KPluginMetaData::mimeTypes(), which a top-level "MimeTypes" does not fill,
# and a plugin with none is never asked for any file.
thumb=$(python3 -c '
import json, sys
d = json.load(open(sys.argv[1]))
if "MimeTypes" in d or not d.get("KPlugin", {}).get("MimeTypes"):
    sys.exit("FAIL: vvthumbnail.json must list its types in KPlugin.MimeTypes")
print("\n".join(d["KPlugin"]["MimeTypes"]))' "$here/vvthumbnail.json" | sort)
extr_json=$(python3 -c 'import json,sys; print("\n".join(json.load(open(sys.argv[1]))["MimeTypes"]))' \
          "$here/vvextractor.json" | sort)
extr_cpp=$(grep -o 'QStringLiteral("[^"]*/[^"]*")' "$here/vvextractor.cpp" \
          | sed 's/QStringLiteral("\(.*\)")/\1/' | sort)

thirdparty=(application/rdata)
own=$(grep -vxF -f <(printf '%s\n' "${thirdparty[@]}") <<<"$desktop")
# shellcheck disable=SC2086
if ! "$vvkdetest" --mime-types $own; then fail=1; fi
extra=$(comm -23 <(printf '%s\n' "$thumb" "$extr_json" | sort -u) <(printf '%s\n' "$desktop"))
if [[ -n $extra ]]; then echo "FAIL: plugin types missing from the .desktop entry:"; echo "$extra"; fail=1; fi
if [[ $extr_json != "$extr_cpp" ]]; then
  echo "FAIL: vvextractor.json and vvextractor.cpp list different types:"
  diff <(echo "$extr_json") <(echo "$extr_cpp") || true
  fail=1
fi
for t in application/x-cram text/x-fasta application/x-compressed-fasta; do
  if grep -qx "$t" <<<"$thumb"$'\n'"$extr_json"; then
    echo "FAIL: $t must not be handled by the thumbnailer / extractor"; fail=1
  fi
  if ! grep -qx "$t" <<<"$desktop"; then echo "FAIL: $t missing from the .desktop entry"; fail=1; fi
done

if (( fail )); then exit 1; fi
echo "MIME check passed: $(( ${#expect[@]} / 2 )) files, $(wc -l <<<"$desktop") .desktop types, $(wc -l <<<"$thumb") thumbnailer types, $(wc -l <<<"$extr_json") extractor types"
