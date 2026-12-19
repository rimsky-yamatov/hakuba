# Hakuba

Hakuba(白馬)は、[Raicho](https://github.com/raicho-ir/raicho) の SSA 中間表現を通してコンパイルされる、
小さな静的型付きシステムプログラミング言語です。構文は Go と C の中間のような見た目で、ガベージコレクタも
ランタイムもありません。1 つのコンパイラから、複数のプラットフォーム向けのスタンドアロン実行ファイルを出力できます。

```
import "std/io"

struct Vec { x, y: f64 }

fn (v: Vec) dot(w: Vec) -> f64 {
    return v.x * w.x + v.y * w.y
}

fn main() {
    a := Vec{ x: 1.0, y: 2.0 }
    io.println_int(a.dot(a) as i64)   // 5
}
```

## 特徴

- **小さく明示的**: 固定幅の整数、明示的なキャスト(`x as u8`)、暗黙の型変換なし、隠れたメモリ確保なし。
- **既定で安全、必要なら高速**: 整数オーバーフロー、範囲外の添字、不正なスライス境界、過大なシフトは trap します。
  ラップ演算(`+%`)と飽和演算(`+|`)は明示的に書きます。`--no-overflow-check` / `--no-bounds-check` で検査を外せます。
- **スライス・構造体・タプル・メソッド・列挙型・`defer`・`for ... in`**、関数ポインタ、モジュールを備えています。
- **スタンドアロン出力**: `hakuba build` は外部リンカも libc も使わず、x86-64 / AArch64 / RISC-V 64 向けの
  静的な ELF・PE・Mach-O 実行ファイルを書き出します。
- **リファレンスインタプリタ**: `hakuba run --interp` は Raicho の検査付きインタプリタで実行し、
  未初期化メモリの読み出しなどの未定義動作を検出します。
- **rcc 経由の C 連携**: `--link file.c` で [rcc](https://github.com/raicho-ir/rcc) が C をコンパイルし、
  IR レベルでリンクします。

## はじめかた

```sh
git clone --recursive https://github.com/rimsky-yamatov/hakuba.git
cd hakuba
make            # build/hakuba を生成(サブモジュールの libraicho も一緒にビルド)
make rcc        # 任意: --link で使う C フロントエンド
make check      # テストスイートとクロスコンパイル確認を実行

build/hakuba run examples/hello.hkb
build/hakuba build examples/sort.hkb -o sort && ./sort
build/hakuba build examples/hello.hkb -t aarch64-linux -o hello-arm64
```

必要なもの: C11 コンパイラと `make` のみです。標準ライブラリはコンパイラに埋め込まれています。

## ドキュメント

- [言語リファレンス](docs/LANGUAGE.md)(英語)
- [標準ライブラリ](docs/STDLIB.md)
- [ABI と低レベル化](docs/ABI.md)
- [C との相互運用](docs/INTEROP.md)
- [コンパイラの仕組み](docs/INTERNALS.md)

## ステータス

Hakuba はまだ若いプロジェクトです。言語は意図的に小さく保たれており、1.0 までに変わる部分があります。
既知の制限(ジェネリクス・クロージャ・共用体なし、など)は言語リファレンスにまとめています。

## ライセンス

[Apache-2.0](LICENSE-APACHE) または [MIT](LICENSE-MIT) のデュアルライセンスです。
Raicho と rcc はサブモジュールとして、それぞれのライセンスで含まれています。
