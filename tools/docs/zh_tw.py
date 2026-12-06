"""README＋docs 三語整理：簡中→繁中（OpenCC s2twp＋台灣用詞修正）、統一語言列、繁中檔連結改指繁中版。

用法（簡中原文更新後重跑；繁中檔由本腳本產生，不要手改）：
    pip install opencc-python-reimplemented
    python tools/docs/zh_tw.py
"""
import argparse
import glob
import os
import re
import opencc

__version__ = '1.0.0'
_parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
_parser.add_argument('-v', '--version', action='version', version=__version__)
_parser.parse_args()
os.chdir(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
tw = opencc.OpenCC('s2twp')
FIX = [('擴充套件', '擴充'), ('充套件', '充'), ('區域性', '局部'), ('全域性', '全域'), ('畫素', '像素'),
       ('重新整理', '刷新'), ('分割槽', '分割區'), ('引數', '參數'), ('回撥', '回呼'), ('影象', '影像'),
       ('映象', '映像'), ('後設資料', '中繼資料'), ('藍芽', '藍牙'), ('釋出', '發布'), ('控制元件', '元件'),
       (re.compile(r'字型檔(?!案)'), '字庫'), ('進位制', '進位'), ('例項', '實例'), ('永續', '持久'),
       ('後臺', '後台'), ('只讀', '唯讀'), ('攝像頭', '攝影鏡頭'), ('構建', '建置'), ('示例', '範例'),
       ('獲取', '取得'), ('質量', '品質'), ('服務端', '伺服器端'), ('關屏', '關螢幕'), ('全屏', '全畫面')]
HAN = re.compile(r'[一-鿿]')

def write(path, text):
    tmp = path + '.tmp'
    with open(tmp, 'w', encoding='utf-8') as f:
        f.write(text)
    os.replace(tmp, path)

def read(path):
    return open(path, encoding='utf-8').read()

# ── 分家族：stem → {en, zn, tw}
files = ['README.md', 'README_zn.md'] + sorted(f for f in glob.glob('docs/*.md') if not f.endswith('_zh-TW.md'))
fam: dict[str, dict[str, str]] = {}
for f in files:
    d, b = os.path.split(f)
    stem = re.sub(r'(_zn|_en|\.en)$', '', b[:-3])
    lang = 'zn' if len(HAN.findall(read(f))) >= 100 else 'en'
    fam.setdefault(os.path.join(d, stem), {})[lang] = f
for stem, m in fam.items():
    if 'zn' in m:
        m['tw'] = stem + '_zh-TW.md'

def fix(t):
    for a, b in FIX:
        t = a.sub(b, t) if hasattr(a, 'sub') else t.replace(a, b)
    return t

def slug(h):
    # GitHub 錨點：小寫、去標點（保留中文）、空白轉 -
    h = re.sub(r'[`*]', '', h).strip().lower()
    return ''.join(c for c in h if c.isalnum() or c in ' -_').replace(' ', '-')

# ── 繁中檔
for stem, m in fam.items():
    if 'zn' not in m:
        continue
    t = tw.convert(read(m['zn']))
    for a, b in FIX:
        t = a.sub(b, t) if hasattr(a, 'sub') else t.replace(a, b)
    write(m['tw'], t)

# ── 繁中檔連結：指向同家族（簡中或英文）者改指繁中版
member = {os.path.normpath(p): m['tw'] for m in fam.values() if 'tw' in m for k, p in m.items() if k != 'tw'}
LINK = re.compile(r'\]\(([^)\s#]+\.md)(#[^)\s]*)?\)')
for m in fam.values():
    if 'tw' not in m:
        continue
    path = m['tw']
    d = os.path.dirname(path)
    def repl(mo):
        target = os.path.normpath(os.path.join(d, mo.group(1)))
        if target in member:
            return '](' + os.path.relpath(member[target], d or '.') + (mo.group(2) or '') + ')'
        anchor = mo.group(2)
        if anchor and os.path.exists(target):
            # 目標檔沒轉繁中：錨點還原成目標檔原標題（比對轉換後的錨點）
            for h in re.findall(r'^#+ (.*)$', read(target), re.M):
                if fix(tw.convert(h)) == fix(tw.convert(anchor[1:])) or slug(fix(tw.convert(h))) == anchor[1:]:
                    return '](' + mo.group(1) + '#' + slug(h) + ')'
        return mo.group(0)
    write(path, LINK.sub(repl, read(path)))

# ── 統一語言列：English | 简体中文 | 繁體中文，目前語言粗體，只列存在的版本
NAMES = [('en', 'English'), ('zn', '简体中文'), ('tw', '繁體中文')]
BAR = re.compile(r'^(\*\*[^*\n]+\*\*|\[[^\]\n]+\]\([^)\n]+\))( *\| *(\*\*[^*\n]+\*\*|\[[^\]\n]+\]\([^)\n]+\)))*\s*$')
for m in fam.values():
    if len(m) < 2:
        continue
    for lang, path in m.items():
        parts = [f'**{n}**' if k == lang else f'[{n}]({os.path.basename(m[k])})' for k, n in NAMES if k in m]
        bar = ' | '.join(parts)
        lines = read(path).split('\n')
        idx = next((i for i, line in enumerate(lines[:12]) if BAR.match(line) and re.search(r'English|中文', line)), None)
        if idx is not None:
            lines[idx] = bar
        else:
            h1 = next(i for i, line in enumerate(lines) if line.startswith('# '))
            lines[h1 + 1:h1 + 1] = ['', bar]
        write(path, '\n'.join(lines))
print({k: sorted(v) for k, v in fam.items()})
