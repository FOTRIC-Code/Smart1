---
name: http-api-endpoint
description: 在 Parkia.Cube 的 net_app 里新增或修改 HTTP 接口，走完路由常量、线上数据结构、字段表、校验、处理函数、分发、鉴权、落盘配置、网页调用和 Postman 契约。在被要求加接口、把配置字段暴露成 HTTP、改请求或响应形状，或让 app/www 调用新接口时使用。
compatibility: 适用于 Parkia.Cube net_app 的 mongoose HTTP 服务与 Vue 3 前端（app/www）。
---

# 新增或修改 HTTP 接口

按顺序改这些文件。漏了分发或鉴权，接口不可达或返回 403。写法照 `http_api_transfer.c`、`http_api_system.c` 里已有的接口。

## 任务清单

```text
任务进度：
- [ ] 1. http_api_routes.h          加 ROUTE_* 常量
- [ ] 2. http_dto.h                 加 *_dto、fields 声明、校验声明
- [ ] 3. http_dto.c                 加字段表、FC_DEF、校验实现
- [ ] 4. config_types.h 与 config_manager   落盘字段（需要保存时）
- [ ] 5. http_api_common.h          声明处理函数
- [ ] 6. http_api_<域>.c            用宏实现处理函数
- [ ] 7. http_api.c                 加进对应方法的分发表
- [ ] 8. http_authz.c               加鉴权条目
- [ ] 9. app/www/src/api.ts         前端调用
- [ ] 10. Postman 集合与架构文档第 7 节
```

## 不要漏的约定

- 路由常量不带前导 `/`，按「模块/资源」命名，与同文件已有常量一致。
- 校验只放在 `http_dto`。`config_manager` 只读写。
- 需要落盘时，`*_cfg` 自己定义结构体，按字段拷贝，路径用 `NET_CFG_*_PATH`。
- 处理函数用 `http_api_common.h` 里的宏。写入是合并语义：请求没带的字段保留当前值。不需要校验时用 `HANDLE_PUT_BODY`。
- 分发表按方法分开，处理函数不判断 HTTP 方法。写入接口传入 `body, len`。
- `http_authz.c` 里没登记的路由直接拒绝。要放行所有方法时，方法名填 `NULL`。
- `api.ts` 里的路径与 `ROUTE_*` 字面一致，不带根前缀。
- 同步 `docs/Parkia.Cube.postman_collection.json` 和 `app/net_app/docs/ARCHITECTURE.md` 第 7 节。
