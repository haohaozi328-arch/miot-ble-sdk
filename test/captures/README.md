# 真机抓包证据目录 (`test/captures/`)

本目录用于存放**真机空口/HCI 抓包**（`btsnoop_hci.log`、`.pcap`、`.pcapng`），与 [`test/fixtures/`](../fixtures/) 严格区分：

| 目录 | 来源 | 证明力 |
|---|---|---|
| [`test/fixtures/`](../fixtures/) | 手写 / 从工程常数整理的 `.cap` 用例（41 台） | **回归证明**：证明 SDK 编解码与接口不退化 |
| `test/captures/`（本目录） | 真机 `btsnoop` / `.pcap` 原始抓包 | **实证证明**：证明解析器对得上真机实际发出的字节流 |

## 放入真抓包后如何回放

```bash
python tools/replay_matrix.py --pcap test/captures/<your_btsnoop_hci.log>
```

`tools/replay_matrix.py` 也会在每次执行矩阵时自动扫描本目录下的 `.pcap` / `.btsnoop` / `*btsnoop*.log` 文件并单独列出。
