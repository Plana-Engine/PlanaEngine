import sys; sys.path.insert(0,"scripts/content"); import fetch_city_alley as f
d=float(sys.argv[1]); f.cook(f.default_cooker(),*f.write_wall(f.FACTORY,"brick",d))
