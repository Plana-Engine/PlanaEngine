# runfetch.py : the alley script of the current worktree, with the downloads of the rays worktree
import sys,pathlib; sys.path.insert(0,"scripts/content"); import fetch_city_alley as f
print(f.DOWNLOADS, f.DOWNLOADS.exists()); f.download_all=lambda *a,**k:None
sys.argv=[sys.argv[0]]; f.main()
