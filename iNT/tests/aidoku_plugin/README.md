# Aidoku 回环书源

这套测试在本机提供一个可安装的 `.aix` 书源。Aidoku 自己下载、解包并运行 WebAssembly 模块，然后向本机请求书目、章节和图片。测试书目为 Field Notes，第一章为 Test chapter，包含两张用于比对颜色的测试图。无需账号或第三方漫画服务。

## 准备依赖

在仓库根目录运行。需要项目的 Python 3.13 环境、Git、Rust 和 Windows MSVC 构建工具。实测使用 Rust 1.90.0。若使用 rustup，可用 `rustup target add wasm32-unknown-unknown` 安装对应标准库。PATH 中找不到 Cargo 时，脚本也可使用已有的 `.cache/wsm-probe/toolchain`。

```powershell
.venv/Scripts/python.exe -B tests/aidoku_plugin --prepare
```

只有准备步骤需要联网。Cargo 按 [Cargo.lock](Cargo.lock) 获取依赖并编译模块。如果使用 Rust 1.90.0 且缺少 WebAssembly 标准库，脚本会从 Rust 官方下载对应归档，按 SHA-256 校验后解压到项目缓存。依赖、工具链补充文件和编译结果保存在 `.cache/aidoku-plugin/repro`，不改动全局工具链。

## 启动与检查

```powershell
.venv/Scripts/python.exe -B tests/aidoku_plugin --port 4568
```

服务仅绑定 `127.0.0.1`。启动时使用 `cargo build --locked --offline`，将实际端口编入模块。可省略 `--port` 自动选择端口。按 Ctrl+C 停止。请在应用库的临时副本中，使用 `tools/ipa.py run --network loopback` 启动 Aidoku。在书源列表添加终端打印的地址，例如 `http://127.0.0.1:4568/index.min.json`，再从 Browse 安装 iUWP Books。安装后重用同一端口，换端口需在新的临时应用库重新安装。

在 `tests/` 下的 Python 测试中可使用以下接口。将安装、启动和翻页操作放在 `with` 内，等待相应的页面或回调再做断言。

```python
from aidoku_plugin import serve

with serve() as source:
    print(source.url)
    # 在此让 Aidoku 从 source.url 加载书源列表、安装书源并打开章节。
    assert "/sources/en.iuwp-v1.aix" in source.events
    assert all(path in source.events for path in ("/catalog", "/details", "/pages", "/1.png"))
    assert source.files["/1.png"] != source.files["/2.png"]
```

`source.events` 按收到的顺序记录命中资源的 GET 路径。缓存和预取会影响请求次数、顺序。检查翻页时还需比对画面或应用保存的进度。默认从右向左阅读，第一页为绿色底一条白线，第二页为橙色底两条白线。两张图均为 780 × 1200，背景色见 `PAGE_COLORS`。

## 来源

[lib.rs](lib.rs) 参考 [Aidoku 官方书源示例](https://github.com/Aidoku/aidoku-rs/tree/ae6485e3c14ecd1fd5497d170eae884c68d04a87/examples/example-source)，直接依赖同一提交的 aidoku 0.3.0。打包、索引及相对地址遵循 [aidoku-cli](https://github.com/Aidoku/aidoku-rs/tree/ae6485e3c14ecd1fd5497d170eae884c68d04a87/crates/cli/src/commands) 的 package 和 build 命令。保留上游的 [MIT 许可证](LICENSE)，生成的安装包也包含一份。
