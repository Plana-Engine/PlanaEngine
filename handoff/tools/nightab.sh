# nightab.sh <file> <copy a> <copy b>: GPU time of the night alley with each copy of a shader, twice
for r in $2 $3 $2 $3; do cp $r $1; echo "== $r"; EXE=plana_hi.exe timeout 150 python -B scratch/allq_gap.py ${4:-night} 2>&1 | grep -E "^pass|^ALL|^HdrPbr|^DepthStencilPrepass " ; done
