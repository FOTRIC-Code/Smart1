import { createAlova } from 'alova';
import adapterFetch from 'alova/fetch';
import { isProdMode } from '@/utils/env';
import { ResultEnum } from '@/data/enums';
import { isUrl } from '@/utils';
import { roundFloatsDeep } from '@/utils/number';

const PROXY_PATHS = ['/system', '/streaming', '/image', '/thermal', '/storage'];
const BASIC_AUTH = `Basic ${btoa('admin:admin')}`;

export const http = createAlova({
  baseURL: '',
  cacheFor: {
    POST: { mode: 'memory', expire: 0 },
    GET: { mode: 'memory', expire: 0 },
    HEAD: 0,
  },
  cacheLogger: process.env.NODE_ENV === 'development',
  requestAdapter: adapterFetch(),
  beforeRequest(method) {
    if (!method.meta?.ignoreToken) {
      method.config.headers['Authorization'] = BASIC_AUTH;
    }

    // 开发模式：将设备路径重写为 /api 前缀以触发 Vite proxy
    const urlStr = (method.url || '') as string;
    if (!isUrl(urlStr) && !isProdMode()) {
      for (const p of PROXY_PATHS) {
        if (urlStr.startsWith(p)) {
          method.url = `/api${urlStr}`;
          return;
        }
      }
    }
    // 生产模式：同源访问，无需改写路径
  },
  responded: {
    onSuccess: async (response) => {
      if (response.status === 401) {
        throw new Error('Unauthorized');
      }

      const res = (response.json && (await response.json())) || response.body;
      const { message, code, data } = res ?? {};

      if (code === 401 || code === -401) {
        throw new Error('Unauthorized');
      }

      if (ResultEnum.SUCCESS === code) {
        return roundFloatsDeep(data);
      }

      // 业务失败由调用方（页面）自行弹框提示，不在此直接展示 API message
      throw new Error(message || 'Request failed');
    },
    onError: (error) => {
      throw error;
    },
  },
});
