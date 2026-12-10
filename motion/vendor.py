#!/usr/bin/env python3
"""Stage pinned optional scroll assets without npm/Node or runtime CDN requests."""
import base64, hashlib, io, json, sys, tarfile
from pathlib import Path
from urllib.request import Request, urlopen

PACKAGES = {
    "gsap": ("3.15.0", ("dist/gsap.min.js", "dist/ScrollTrigger.min.js")),
    "lenis": ("1.3.30", ("dist/lenis.min.js", "dist/lenis.css")),
}

def get(url, maximum):
    with urlopen(Request(url, headers={"User-Agent":"Tern-scroll-assets/1"}), timeout=25) as response:
        data = response.read(maximum+1)
    if len(data)>maximum: raise ValueError("Oversized scroll dependency")
    return data

def stage(dest):
    dest.mkdir(parents=True, exist_ok=True)
    for name,(version,files) in PACKAGES.items():
        meta=json.loads(get(f"https://registry.npmjs.org/{name}/{version}",2_000_000))
        if meta["name"]!=name or meta["version"]!=version: raise ValueError("Unexpected package")
        dist=meta["dist"]
        expected=f"https://registry.npmjs.org/{name}/-/{name}-{version}.tgz"
        if dist["tarball"]!=expected: raise ValueError("Unexpected package origin")
        archive=get(expected,12_000_000)
        integrity="sha512-"+base64.b64encode(hashlib.sha512(archive).digest()).decode()
        if integrity not in dist["integrity"].split(): raise ValueError("Package integrity mismatch")
        with tarfile.open(fileobj=io.BytesIO(archive),mode="r:gz") as tar:
            for path in files:
                member=tar.getmember("package/"+path)
                if not member.isfile() or member.size>2_000_000: raise ValueError("Invalid runtime asset")
                (dest/Path(path).name).write_bytes(tar.extractfile(member).read())
            for member in tar.getmembers():
                if member.isfile() and member.name.count("/")==1 and Path(member.name).name.lower().startswith("license"):
                    (dest/(name+"-"+Path(member.name).name)).write_bytes(tar.extractfile(member).read())
        (dest/(name+"-package.json")).write_text(json.dumps({"name":name,"version":version,"license":meta.get("license"),"integrity":integrity})+"\n")
    (dest/"scroll.mjs").write_bytes(Path(__file__).with_name("scroll.mjs").read_bytes())

if __name__=="__main__": stage(Path(sys.argv[1]))
