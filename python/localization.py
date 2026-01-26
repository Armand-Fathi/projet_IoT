"""
设备定位算法模块 - 基于AP精确坐标和RSSI值
输入: 当前设备扫描到的AP列表 (MAC和RSSI)
输出: 设备的估计位置（可能在任意位置）
"""
import math
import numpy as np
from scipy.optimize import least_squares
from ap_database import ap_database

class DeviceLocalizer:
    """基于AP精确坐标的设备定位器"""

    def __init__(self, path_loss_exponent=3.0, reference_rssi=-30, reference_distance=1.0):
        """
        初始化设备定位器

        参数:
        - path_loss_exponent: 路径损耗指数 (2-4)
        - reference_rssi: 参考距离(1米)处的RSSI值
        - reference_distance: 参考距离(米)
        """
        self.path_loss_exponent = path_loss_exponent
        self.reference_rssi = reference_rssi
        self.reference_distance = reference_distance

    def rssi_to_distance(self, rssi):
        """
        将RSSI值转换为距离估计（米）
        使用对数距离路径损耗模型

        RSSI = RSSI0 - 10*n*log10(d/d0)
        d = d0 * 10^((RSSI0 - RSSI) / (10*n))
        """
        if rssi >= self.reference_rssi:
            return self.reference_distance

        # 计算距离
        distance = self.reference_distance * 10 ** (
            (self.reference_rssi - rssi) / (10 * self.path_loss_exponent)
        )

        # 限制最大距离（100米，室内环境）
        return min(distance, 100)

    def distance_to_rssi(self, distance):
        """
        将距离转换为RSSI估计
        RSSI = RSSI0 - 10*n*log10(d/d0)
        """
        if distance <= self.reference_distance:
            return self.reference_rssi

        rssi = self.reference_rssi - 10 * self.path_loss_exponent * math.log10(distance / self.reference_distance)
        return rssi

    def trilateration_localization(self, ap_scan_data):
        """
        三边测量定位算法
        使用AP精确坐标和RSSI值估计设备位置

        参数:
        - ap_scan_data: 字典 {mac: rssi, ...}

        返回:
        - 设备位置估计 {'latitude': lat, 'longitude': lon, 'confidence': confidence}
        """
        if len(ap_scan_data) < 3:
            # AP数量不足，无法进行三边测量
            return self.weighted_centroid_localization(ap_scan_data)

        # 收集有效的AP数据
        ap_points = []

        for mac, rssi in ap_scan_data.items():
            # 获取AP的精确坐标
            ap_info = ap_database.get_ap(mac)

            if ap_info:
                # 根据RSSI估计距离
                distance = self.rssi_to_distance(rssi)

                ap_points.append({
                    'mac': mac,
                    'latitude': ap_info['latitude'],
                    'longitude': ap_info['longitude'],
                    'distance': distance,
                    'rssi': rssi
                })

        if len(ap_points) < 3:
            return self.weighted_centroid_localization(ap_scan_data)

        try:
            # 使用非线性最小二乘法进行三边测量
            initial_guess = self.calculate_initial_guess(ap_points)

            # 定义残差函数
            def residual_function(params):
                lat, lon = params
                residuals = []

                for ap in ap_points:
                    # 计算设备到AP的估计距离
                    estimated_distance = self.calculate_distance(lat, lon, ap['latitude'], ap['longitude'])

                    # 计算残差（估计距离与实际距离的差异）
                    residual = estimated_distance - ap['distance']
                    residuals.append(residual)

                return residuals

            # 使用最小二乘法优化
            result = least_squares(residual_function, initial_guess, method='lm')

            if result.success:
                estimated_lat, estimated_lon = result.x

                # 计算置信度
                confidence = self.calculate_confidence(ap_scan_data, len(ap_points))

                # 计算残差大小
                residuals = result.fun
                rmse = np.sqrt(np.mean(np.square(residuals)))

                return {
                    'latitude': float(estimated_lat),
                    'longitude': float(estimated_lon),
                    'confidence': confidence,
                    'rmse': float(rmse),
                    'valid_ap_count': len(ap_points),
                    'total_ap_count': len(ap_scan_data),
                    'method': 'trilateration',
                    'used_aps': ap_points
                }
            else:
                # 优化失败，使用加权质心算法
                return self.weighted_centroid_localization(ap_scan_data)

        except Exception as e:
            print(f"三边测量失败: {e}")
            # 失败时回退到加权质心算法
            return self.weighted_centroid_localization(ap_scan_data)

    def weighted_centroid_localization(self, ap_scan_data):
        """
        加权质心定位算法
        基于AP精确坐标和RSSI值估计设备位置

        参数:
        - ap_scan_data: 字典 {mac: rssi, ...}

        返回:
        - 设备位置估计 {'latitude': lat, 'longitude': lon, 'confidence': confidence}
        """
        if not ap_scan_data:
            return None

        total_weight = 0
        weighted_lat = 0
        weighted_lon = 0

        valid_ap_count = 0
        ap_points = []

        for mac, rssi in ap_scan_data.items():
            # 获取AP的精确坐标
            ap_info = ap_database.get_ap(mac)

            if ap_info:
                # AP的精确坐标
                lat = ap_info['latitude']
                lon = ap_info['longitude']

                # 计算权重：信号越强，权重越大
                # 使用距离倒数作为权重（距离越小，权重越大）
                distance = self.rssi_to_distance(rssi)
                weight = 1.0 / (distance + 0.001)  # 避免除零

                weighted_lat += lat * weight
                weighted_lon += lon * weight
                total_weight += weight
                valid_ap_count += 1

                ap_points.append({
                    'mac': mac,
                    'latitude': lat,
                    'longitude': lon,
                    'distance': distance,
                    'rssi': rssi,
                    'weight': weight
                })

        if valid_ap_count == 0:
            return None

        if total_weight > 0:
            estimated_lat = weighted_lat / total_weight
            estimated_lon = weighted_lon / total_weight

            # 计算置信度
            confidence = self.calculate_confidence(ap_scan_data, valid_ap_count)

            return {
                'latitude': estimated_lat,
                'longitude': estimated_lon,
                'confidence': confidence,
                'valid_ap_count': valid_ap_count,
                'total_ap_count': len(ap_scan_data),
                'method': 'weighted_centroid',
                'used_aps': ap_points
            }

        return None

    def calculate_initial_guess(self, ap_points):
        """
        计算三边测量的初始猜测位置
        使用所有AP坐标的平均值
        """
        if not ap_points:
            return [48.8461, 2.3567]  # 默认坐标

        avg_lat = sum(ap['latitude'] for ap in ap_points) / len(ap_points)
        avg_lon = sum(ap['longitude'] for ap in ap_points) / len(ap_points)

        return [avg_lat, avg_lon]

    def calculate_distance(self, lat1, lon1, lat2, lon2):
        """
        计算两个坐标点之间的距离（米）
        使用Haversine公式（球面距离）
        """
        # 将经纬度转换为弧度
        lat1_rad = math.radians(lat1)
        lon1_rad = math.radians(lon1)
        lat2_rad = math.radians(lat2)
        lon2_rad = math.radians(lon2)

        # 经纬度差值
        dlat = lat2_rad - lat1_rad
        dlon = lon2_rad - lon1_rad

        # Haversine公式
        a = math.sin(dlat/2)**2 + math.cos(lat1_rad) * math.cos(lat2_rad) * math.sin(dlon/2)**2
        c = 2 * math.atan2(math.sqrt(a), math.sqrt(1-a))

        # 地球半径（米）
        R = 6371000.0

        return R * c

    def calculate_confidence(self, ap_scan_data, valid_ap_count):
        """
        计算定位结果的置信度

        参数:
        - ap_scan_data: AP扫描数据
        - valid_ap_count: 有效的AP数量

        返回:
        - 置信度 (0.0-1.0)
        """
        if valid_ap_count == 0:
            return 0.0

        # 基于AP数量的分数
        ap_count_score = min(valid_ap_count / 5, 1.0) * 0.4

        # 基于信号强度的分数
        if ap_scan_data:
            rssi_values = list(ap_scan_data.values())
            avg_rssi = sum(rssi_values) / len(rssi_values)
            rssi_score = max(0, (avg_rssi + 100) / 70) * 0.3
        else:
            rssi_score = 0

        # 基于信号一致性的分数
        if len(ap_scan_data) > 1:
            rssi_std = np.std(rssi_values) if len(rssi_values) > 1 else 0
            consistency_score = max(0, 1.0 - rssi_std / 30) * 0.3
        else:
            consistency_score = 0.1

        confidence = ap_count_score + rssi_score + consistency_score

        # 确保置信度在0-1之间
        return min(confidence, 1.0)

    def visualize_localization(self, ap_points, device_position):
        """
        生成定位可视化数据

        返回:
        - 可视化数据，包含AP位置、估计距离圆、设备位置
        """
        if not ap_points or not device_position:
            return None

        visualization_data = {
            'device_position': device_position,
            'ap_points': ap_points,
            'circles': []
        }

        # 为每个AP生成距离圆
        for ap in ap_points:
            circle_points = self.generate_circle_points(
                ap['latitude'],
                ap['longitude'],
                ap['distance']
            )

            visualization_data['circles'].append({
                'center': {'latitude': ap['latitude'], 'longitude': ap['longitude']},
                'radius': ap['distance'],
                'points': circle_points
            })

        return visualization_data

    def generate_circle_points(self, center_lat, center_lon, radius_meters, num_points=36):
        """
        生成圆的点坐标（用于可视化）
        """
        points = []

        for i in range(num_points):
            angle = 2 * math.pi * i / num_points

            # 计算偏移（简化处理，适用于小范围）
            # 1度纬度 ≈ 111,000米，1度经度 ≈ 111,000 * cos(latitude)米
            lat_offset = (radius_meters * math.cos(angle)) / 111000.0
            lon_offset = (radius_meters * math.sin(angle)) / (111000.0 * math.cos(math.radians(center_lat)))

            point_lat = center_lat + lat_offset
            point_lon = center_lon + lon_offset

            points.append({'latitude': point_lat, 'longitude': point_lon})

        return points

# 全局设备定位器实例
device_localizer = DeviceLocalizer()