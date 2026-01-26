"""
AP数据库模块 - 从Excel文件读取AP的精确坐标信息
表头: MAC, RSSI, longitude, latitude
"""
import os
import pandas as pd
from collections import defaultdict

class APDatabase:
    """AP数据库管理类"""

    def __init__(self, excel_file='database_gps.xlsx'):
        self.excel_file = excel_file
        self.ap_data = {}  # AP数据 {mac: {latitude, longitude, avg_rssi}}
        self.load_ap_database()

    def load_ap_database(self):
        """从Excel文件加载AP数据库"""
        if not os.path.exists(self.excel_file):
            print(f"警告: Excel文件 {self.excel_file} 不存在")
            return

        try:
            # 读取Excel文件
            df = pd.read_excel(self.excel_file)

            print(f"Excel文件列名: {df.columns.tolist()}")
            print(f"数据行数: {len(df)}")

            # 检查必要的列
            required_columns = ['MAC', 'RSSI', 'longitude', 'latitude']

            # 尝试匹配列名（不区分大小写）
            column_mapping = {}
            for required in required_columns:
                found = False
                for actual in df.columns:
                    if required.lower() in actual.lower():
                        column_mapping[required] = actual
                        found = True
                        break
                if not found:
                    print(f"错误: 未找到列 '{required}'")
                    return

            # 处理每一行数据
            for index, row in df.iterrows():
                try:
                    # 获取MAC地址
                    mac = str(row[column_mapping['MAC']]).strip().upper()

                    # 标准化MAC地址格式
                    mac = self.standardize_mac(mac)

                    # 获取RSSI值
                    rssi = float(row[column_mapping['RSSI']])

                    # 获取坐标
                    longitude = float(row[column_mapping['longitude']])
                    latitude = float(row[column_mapping['latitude']])

                    # 存储AP数据
                    if mac not in self.ap_data:
                        self.ap_data[mac] = {
                            'mac': mac,
                            'latitude': latitude,
                            'longitude': longitude,
                            'rssi_samples': [],
                            'description': f"AP: {mac}"
                        }

                    # 添加RSSI样本
                    self.ap_data[mac]['rssi_samples'].append(rssi)

                except Exception as e:
                    print(f"警告: 无法解析行 {index}: {e}")
                    print(f"行数据: {row}")

            # 计算每个AP的平均RSSI
            for mac, data in self.ap_data.items():
                if data['rssi_samples']:
                    data['avg_rssi'] = sum(data['rssi_samples']) / len(data['rssi_samples'])
                else:
                    data['avg_rssi'] = -70  # 默认值

                # 清理样本列表，只保留统计信息
                data['sample_count'] = len(data['rssi_samples'])
                data.pop('rssi_samples', None)

            print(f"成功加载 {len(self.ap_data)} 个AP")

            # 打印前几个AP作为验证
            print("\n前5个AP数据:")
            for i, (mac, data) in enumerate(list(self.ap_data.items())[:5]):
                print(f"  {i+1}. {mac}: 纬度={data['latitude']}, 经度={data['longitude']}, 平均RSSI={data.get('avg_rssi', 'N/A')}")

        except Exception as e:
            print(f"加载AP数据库错误: {e}")
            import traceback
            traceback.print_exc()

    def standardize_mac(self, mac):
        """标准化MAC地址格式"""
        # 移除所有可能的分隔符并转为大写
        mac = str(mac).strip().upper()
        mac = mac.replace(':', '').replace('-', '').replace('.', '').replace(' ', '')

        # 确保是有效的MAC地址格式（12位十六进制）
        if len(mac) == 12 and all(c in '0123456789ABCDEF' for c in mac):
            # 在内部存储时添加冒号分隔符
            mac_standardized = ':'.join([mac[i:i + 2] for i in range(0, 12, 2)])
            return mac_standardized

        # 如果已经是有冒号的格式，直接返回
        if len(mac) == 17 and mac.count(':') == 5:
            return mac

        # 如果不是有效的MAC地址，尝试清理
        # 只保留十六进制字符
        cleaned_mac = ''.join(c for c in mac if c in '0123456789ABCDEF')
        if len(cleaned_mac) == 12:
            return ':'.join([cleaned_mac[i:i + 2] for i in range(0, 12, 2)])

        return mac  # 如果无法标准化，返回原始值

    def get_ap(self, mac):
        """获取AP信息"""
        # 标准化输入的MAC地址
        standardized_mac = self.standardize_mac(mac)
        return self.ap_data.get(standardized_mac)

    def get_all_aps(self):
        """获取所有AP"""
        return self.ap_data

    def get_ap_coordinates(self, mac):
        """获取AP坐标"""
        ap = self.get_ap(mac)
        if ap:
            return (ap['latitude'], ap['longitude'])
        return None

    def search_aps_by_location(self, lat, lon, radius_km=0.5):
        """根据位置搜索附近的AP"""
        nearby_aps = []

        for mac, data in self.ap_data.items():
            # 计算距离（简化版球面距离）
            distance = self.calculate_distance(lat, lon, data['latitude'], data['longitude'])

            if distance <= radius_km:
                data_copy = data.copy()
                data_copy['distance_km'] = distance
                nearby_aps.append(data_copy)

        # 按距离排序
        nearby_aps.sort(key=lambda x: x['distance_km'])
        return nearby_aps

    def calculate_distance(self, lat1, lon1, lat2, lon2):
        """计算两个坐标点之间的距离（公里）"""
        # 使用Haversine公式
        from math import radians, sin, cos, sqrt, atan2

        R = 6371.0  # 地球半径，公里

        lat1_rad = radians(lat1)
        lon1_rad = radians(lon1)
        lat2_rad = radians(lat2)
        lon2_rad = radians(lon2)

        dlon = lon2_rad - lon1_rad
        dlat = lat2_rad - lat1_rad

        a = sin(dlat/2)**2 + cos(lat1_rad) * cos(lat2_rad) * sin(dlon/2)**2
        c = 2 * atan2(sqrt(a), sqrt(1-a))

        return R * c

# 全局AP数据库实例
ap_database = APDatabase()