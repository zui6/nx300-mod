# stock/（不随仓库分发）

这里是 NX300 1.45 的原厂二进制样本，**不提交到仓库**（Samsung 版权）。

需要时从你自己的相机上只读拉取并校验：

```powershell
python tools\fetch_stock.py
```

本目录应包含：

| 文件 | 大小 | sha256 |
|---|---|---|
| `di-camera-app-nx300` | 3,217,720 | `05fe6c9e9bb95160567944fb01354b66f6b8a856f29cf5e2ec1b58d24fbe8f78` |
| `libc-2.13.so` | 1,197,388 | `a3605b6ea309ef9fd5db3c30f85482a1fca4b38393e9c98a3be8a2bad284bb13` |
| `libiq-fw-slpcam.so` | 3,993,368 | `430b7df1dbf87657f28ae93af1f550d1a45085b19e388d9d0b725bd448074b76` |
| `libudd.so.3.1` | 1,018,360 | `694fc7e7cf916cd440c0cbe7ebb7613da7019d1c2650907a37b061460775dfba` |

`lut_ram_blob.bin` 不在这里：它是 `blob/build_lut_ram_blob.py` 的构建产物，需要时自己编。
