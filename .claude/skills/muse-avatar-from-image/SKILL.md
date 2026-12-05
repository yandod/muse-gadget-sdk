---
name: muse-avatar-from-image
description: 画像（キャラクターの絵）から ESP32 Muse の 64x64 ピクセルアバター muse_pixel.c を作り、検証して、ボードに書き込める状態まで持っていく。「この画像でアバターを作って」「アバターを差し替えたい」「muse_pixel.c をこの見た目に」などで使う。クラウドセッションでも手元でも動く。
---

# 画像から Muse アバターを作る

ユーザーが添付した画像を元に `muse_pixel.c` を描き起こし、ホストで検証して、
`esp32/avatars/<name>/` にコミットする。手元の環境ならそのままビルドと書き込みまで行う。

## 0. 入力を確認する

- **画像**: 会話に添付されたもの。ファイルとして手元にあれば `esp32/avatars/<name>/reference.<ext>` にコピーする。
- **外せない特徴**: ユーザーが「ここは外せない」と挙げた点。2〜3個が目安。なければ画像から自分で3つ選び、最初の報告で明示する。
- **名前** `<name>`: 英小文字とハイフン。指定がなければキャラクターから決める（例: `phoenix`）。
- **ボード**: 指定がなければ `cores3`。

ユーザーに質問はしない。足りない情報は上の既定値で補う。

## 1. 仕様を読む（毎回）

- `esp32/tools/muse/avatar_prompt.md`: 仕様の本体。API、パレット上限32、Q12固定小数点、性能上限、各モードの動き（ANIMATION BEATS）、include できるヘッダ。**ここに書かれている条件はすべて守る。**
- `esp32/tools/muse/AVATAR_RECIPE.md`: 置き場所とビルドの仕組み。
- `esp32/components/muse/muse_pixel.h`, `esp32/components/muse/muse_speaking.h`

## 2. 土台を選ぶ

`esp32/avatars/*/` の既存アバターから、体の構造がいちばん近いものを土台にする。
近いものがなければ `esp32/avatar/muse_pixel.c`（標準アバター）を使う。

- `esp32/avatars/phoenix/`: 立った鳥。翼、尾羽、頭上の光輪、ヘッドホンがある。白×ゴールド。

土台から引き継ぐもの（見た目に関係ないので書き換えない）:
- スキームの混合
- パレット生成
- まばたきと視線
- オーラ、リング、スパークル、波、思考ドット、スピナー、キーボード、ハート、「!」マーク
- `set_size` / `scale` / `set_background` / `cell_rgb565`

書き換えるもの:
- 固定色テーブル
- 体のパーツ（superellipse や回転楕円）
- 陰影とテクスチャ
- 顔と目口のスタンプ
- 小物
- 各モードでの手足（翼）のポーズ

## 3. 描く

作業ファイルは `esp32/components/muse/avatar/muse_pixel.c`。gitignore 対象で、ビルドとプレビューはこのファイルを読む。

- 1行目に著作権表示を置き、直後のコメントブロックに `Avatar: <説明>` を書く。説明には名前、形、色、性格を含める。`avatar.py` がこのブロックを読む。
- シルエットと色を最優先に合わせる。細部はその後でよい。64px で潰れる細部は省き、雰囲気だけ残す。
- 「外せない特徴」は 64px でもはっきり読めるよう誇張する。
- 顔は体と強いコントラストを付ける。表情は 2〜5px の形で作る。

## 4. 検証と見た目の調整（2〜3周）

```sh
pip install pillow   # なければ。手元の mac で PEP 668 に当たる場合は venv を作る
python3 .claude/skills/muse-avatar-from-image/scripts/preview.py \
    esp32/components/muse/avatar/muse_pixel.c "$TMP/pv"
```

- `host check OK (ASan/UBSan)` が出ること。`-Wall -Werror` と sanitizer の両方を通っている必要がある。
- `$TMP/pv/sheet.png` を Read で見る。全16クリップが8コマずつ並んでいる。拡大して見たいクリップは引数で絞る（例: `... happy error --size 256`）。
- 次の点を確認する。
  - 画像と比べて、シルエット・色・外せない特徴が出ているか。
  - 各モードの見どころが出ているか。
    - LISTENING: 耳に手を当てる。
    - THINKING: あごに手を当てる。
    - working: キーボードを打つ。
    - happy: ジャンプ、^^ 目、ハート。
    - ERROR: X 目、揺れ、赤い配色。
    - OFF: 手を振る。
  - パーツが重なって隠れていないか、輪郭線が汚くないか。
- 気になる点を直して、もう一度回す。

性能を確認する。`muse_pixel_render` を数千回呼ぶ小さなベンチをホストで作り、
`esp32/avatar/muse_pixel.c` と比べて 2 倍を超えないことを確認する。
超える場合は、ピクセルごとのループの範囲を絞るか、テーブルを使う。

## 5. クロスコンパイル（ツールチェーンがあるときだけ）

`xtensa-esp32s3-elf-gcc` か `riscv32-esp-elf-gcc` が PATH にある（`. ~/esp/esp-idf-v6/export.sh` 済み）場合:

```sh
cd esp32
xtensa-esp32s3-elf-gcc -O2 -Wall -Werror -std=gnu17 -I components/muse -c components/muse/avatar/muse_pixel.c -o /dev/null
riscv32-esp-elf-gcc -march=rv32imac_zicsr_zifencei -mabi=ilp32 -O2 -Wall -Werror -std=gnu17 -I components/muse -c components/muse/avatar/muse_pixel.c -o /dev/null
```

ツールチェーンがない場合（クラウドなど）は省略してよい。手元で書き込むときに `avatar.py` が実際のファームウェアビルドで検証する。

## 6. 成果物をコミットする

```sh
mkdir -p esp32/avatars/<name>
cp esp32/components/muse/avatar/muse_pixel.c esp32/avatars/<name>/muse_pixel.c
cp "$TMP/pv/sheet.png" esp32/avatars/<name>/preview.png
git add esp32/avatars/<name>
git commit -m "avatar: <name>"
git push -u origin HEAD
```

- `make_gifs.py` の GIF は全部で 18MB ほどになるのでコミットしない。プレビューは `preview.png` だけにする。
- push 先は **origin（このフォーク）だけ**。upstream（facebookincubator）へは push も PR もしない。
- 現在のブランチがアバターと無関係な作業中のものなら、`avatar/<name>` ブランチを切ってからコミットする。クラウドセッションが用意したブランチなら、そのまま使ってよい。

## 7. ボードに書き込む

**ESP-IDF がありボードが USB でつながっている手元の環境**では、ここまで自分で実行する。

```sh
cd esp32 && . ~/esp/esp-idf-v6/export.sh
python3 tools/muse/avatar.py --reply avatars/<name>/muse_pixel.c --board <board>
```

`avatar.py` は次の順に処理する。
1. ホスト検証
2. ファームウェアビルド
3. `components/muse/avatar/muse_pixel.c` への保存。それまでのファイルは `.prev` として残る。
4. 書き込み

ボードが2台以上つながっているときは `--port` を付ける。ポートは `tools/muse/ports.py <board>` で調べる。
サンドボックス内ではシリアルポートを開けないので、sandbox を無効にして実行する。

**クラウドセッション**では書き込めない（USB がない）。最後の報告に、手元で実行するコマンドを書く。

```sh
git pull
cd esp32 && . ~/esp/esp-idf-v6/export.sh
python3 tools/muse/avatar.py --reply avatars/<name>/muse_pixel.c --board <board>
```

## 8. 報告

日本語で短く報告する。
- `Avatar:` コメントの要約
- 外せない特徴をそれぞれどう表現したか
- 省いた細部
- 検証結果: host check、クロスコンパイル（実施したかどうか）、性能比
- コミットしたブランチ名
- 書き込みの結果、またはクラウドなら手元で実行するコマンド

元に戻すときは `python3 tools/muse/avatar.py --restore previous` を使う。
