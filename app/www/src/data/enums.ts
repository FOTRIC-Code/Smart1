export enum PageEnum {
  BASE_LOGIN = '/login',
  BASE_HOME = '/home',
}

export enum ResultEnum {
  SUCCESS = 0,
}

/** 温宽/增益模式（/thermal/gain 的 mode）：1=固定/手动温宽，2=自动温宽 */
export enum TempWidthMode {
  Fixed = 1,
  Auto = 2,
}

/** 色彩分布类型（/thermal/color_dist 的 type）：1=高温差均衡成像，2=温度线性，3=信号线性 */
export enum ColorDistType {
  TTwb = 1,
  TempLinear = 2,
  AdLinear = 3,
}

/** 图像旋转角度（image_flip 的 rotation 扩展字段，由 net_app 软件实现） */
export enum ImageRotation {
  None = 0,
  R90 = 90,
  R180 = 180,
  R270 = 270,
}

/** 存储卷属性（/storage/info 的 attr）：0=可读写，1=只读 */
export enum StorageAttr {
  ReadWrite = 0,
  ReadOnly = 1,
}

/** 存储卷状态（/storage/info 的 status）：0=已挂载，1=未格式化，2=错误 */
export enum StorageStatus {
  Normal = 0,
  Unformatted = 1,
  Error = 2,
}

/** 格式化进度（/storage/format 的 status） */
export enum StorageFormatStatus {
  InProgress = 0,
  Finished = 1,
  Error = 2,
  Interrupted = 3,
}

export const STORAGE_VOLUME_ID = 0;
export const STORAGE_FORMAT_ALL = 255;
export const STORAGE_NAME_MAX = 63;
export const STORAGE_ALARM_PAGE_SIZE = 20;
