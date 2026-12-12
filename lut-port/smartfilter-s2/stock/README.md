# stock/（不随仓库分发）

ABI7 Session S2 构建要用的 NX300 1.45 原厂库，**不提交到仓库**（Samsung 版权）。

需要时从你自己的相机上只读拉取并校验：

```powershell
python tools\fetch_stock.py
```

本目录应包含：

| 文件 | 大小 | sha256 |
|---|---|---|
| `di-camera-app-nx300` | 3,217,720 | `05fe6c9e9bb95160567944fb01354b66f6b8a856f29cf5e2ec1b58d24fbe8f78` |
| `libcapture-fw-slpcam-nx300.so` | 4,791,652 | `c8daff589b585ed72842db24ad1a073e3028ab5a28f82f21f9bf5bea059030f2` |
| `libdi-alg-ipplatform.so` | 59,452 | `f89efb4df089e392d2a3f121ac8cf29f597b6e5d78d0ea1822e93635de6908a7` |
| `libdi-alg-smartfilter.so` | 47,532 | `d7b574aefd41542e1e867b18e3b598d6809bf8db3c651fd96051c5cca2f7be8a` |
| `libiq-fw-slpcam.so` | 3,993,368 | `430b7df1dbf87657f28ae93af1f550d1a45085b19e388d9d0b725bd448074b76` |
| `libudd.so.3.1` | 1,018,360 | `694fc7e7cf916cd440c0cbe7ebb7613da7019d1c2650907a37b061460775dfba` |
| `libc-2.13.so` | 1,197,388 | `a3605b6ea309ef9fd5db3c30f85482a1fca4b38393e9c98a3be8a2bad284bb13` |
| `libpthread-2.13.so` | 123,261 | `9efdcac03e36b6d770ece6c71af358cb30ef49cb448ed7d016de19ff5f5d475f` |

`tools/build_smartfilter_session.py` 里的 `EXPECTED` 表会对这些文件逐个校验大小与 sha256，对不上就拒绝构建。
