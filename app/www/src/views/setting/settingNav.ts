import type { Component } from 'vue';
import {
  DesktopOutline,
  FlameOutline,
  GlobeOutline,
  ImageOutline,
  ServerOutline,
  ThermometerOutline,
} from '@vicons/ionicons5';

const iconMap: Record<string, Component> = {
  SystemOutlined: DesktopOutline,
  NetworkOutlined: GlobeOutline,
  StorageOutlined: ServerOutline,
  ThermalOutlined: ThermometerOutline,
  FlameOutlined: FlameOutline,
  ImageOutlined: ImageOutline,
};

export function settingMenuIcon(iconName: string | undefined): Component {
  if (!iconName) return DesktopOutline;
  return iconMap[iconName] || DesktopOutline;
}
