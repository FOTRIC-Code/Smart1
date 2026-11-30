export interface IHeaderSetting {
  fixed: boolean;
}

export interface GlobConfig {
  title: string;
  shortName: string;
  webrtcUrl?: string;
  webrtcUrlPort?: string;
}

export interface GlobEnvConfig {
  VITE_GLOB_APP_TITLE: string;
  VITE_GLOB_APP_SHORT_NAME: string;
  VITE_GLOB_API_WEBRTC_URL?: string;
  VITE_GLOB_API_WEBRTC_PORT?: string;
}
