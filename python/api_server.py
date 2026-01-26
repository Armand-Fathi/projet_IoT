from fastapi import FastAPI, HTTPException, Request, WebSocket, WebSocketDisconnect
from fastapi.middleware.cors import CORSMiddleware
from fastapi.responses import HTMLResponse, JSONResponse
from fastapi.staticfiles import StaticFiles
from fastapi.templating import Jinja2Templates
import uvicorn
import os
import json
from datetime import datetime
import asyncio
import threading
import time
from ap_database import ap_database
from localization import device_localizer
import numpy as np
from pydantic import BaseModel, Field
from typing import Dict, List, Optional, Any
from contextlib import asynccontextmanager
import logging

# 配置日志
logging.basicConfig(level=logging.INFO)
logger = logging.getLogger(__name__)

# 定义Pydantic模型
class APScanData(BaseModel):
    """AP扫描数据模型"""
    ap_scan: Dict[str, float] = Field(..., description="AP扫描数据 {mac: rssi, ...}")
    device_id: Optional[str] = Field("unknown", description="设备ID")
    method: Optional[str] = Field("trilateration", description="定位算法: trilateration 或 weighted")
    mode: Optional[str] = Field("batch", description="模式: batch 或 realtime")
    timestamp: Optional[str] = Field(None, description="时间戳")

class RealtimeData(BaseModel):
    """实时数据模型"""
    ap_scan: Dict[str, float] = Field(..., description="AP扫描数据 {mac: rssi, ...}")
    device_id: Optional[str] = Field(None, description="设备ID")
    method: Optional[str] = Field("trilateration", description="定位算法")
    timestamp: Optional[str] = Field(None, description="时间戳")

# 存储设备数据（用于实时显示）
device_trajectories = {}  # 设备轨迹数据
active_devices = {}       # 活跃设备列表
latest_device_positions = {}  # 设备最新位置

# WebSocket连接管理器
class ConnectionManager:
    def __init__(self):
        self.active_connections: List[WebSocket] = []

    async def connect(self, websocket: WebSocket):
        await websocket.accept()
        self.active_connections.append(websocket)
        logger.info(f"✅ WebSocket客户端已连接: {websocket.client}")

    def disconnect(self, websocket: WebSocket):
        self.active_connections.remove(websocket)
        logger.info(f"❌ WebSocket客户端断开连接: {websocket.client}")

    async def send_personal_message(self, message: dict, websocket: WebSocket):
        await websocket.send_json(message)

    async def broadcast(self, message: dict):
        for connection in self.active_connections:
            try:
                await connection.send_json(message)
            except:
                pass

manager = ConnectionManager()

# 应用生命周期管理
@asynccontextmanager
async def lifespan(app: FastAPI):
    # 启动时
    print("=" * 70)
    print("基于AP精确坐标的设备定位系统（含实时定位功能）")
    print("=" * 70)
    print(f"AP数据库文件: {ap_database.excel_file}")
    print(f"AP数量: {len(ap_database.ap_data)}")
    print(f"API端口: 5000")
    print(f"实时定位API: http://localhost:5000/api/realtime/process")
    print(f"实时监控页面: http://localhost:5000/realtime")

    # 显示一些AP信息
    if ap_database.ap_data:
        print("\n前3个AP示例:")
        for i, (mac, info) in enumerate(list(ap_database.ap_data.items())[:3]):
            print(f"  {i + 1}. {mac}:")
            print(f"     坐标: {info['latitude']}, {info['longitude']}")
            print(f"     平均RSSI: {info.get('avg_rssi', 'N/A')}")

    print("=" * 70)
    print("访问地址:")
    print("  1. 主页面: http://localhost:5000")
    print("  2. 实时监控: http://localhost:5000/realtime")
    print("  3. API文档: http://localhost:5000/docs")
    print("=" * 70)

    # 启动定时清理任务
    asyncio.create_task(cleanup_task())

    yield

    # 关闭时
    print("服务器正在关闭...")

# 创建FastAPI应用
app = FastAPI(
    title="AP定位系统",
    description="基于AP精确坐标的设备定位系统（包含实时定位功能）",
    version="1.0.0",
    lifespan=lifespan
)

# 配置CORS
app.add_middleware(
    CORSMiddleware,
    allow_origins=["*"],
    allow_credentials=True,
    allow_methods=["*"],
    allow_headers=["*"],
)

# 配置模板和静态文件
templates = Jinja2Templates(directory="templates")

@app.get("/", response_class=HTMLResponse)
async def index(request: Request):
    """主页面"""
    return templates.TemplateResponse("index.html", {"request": request})

@app.post("/api/locate-device")
async def locate_device(data: APScanData):
    """
    设备定位API
    输入: 当前设备扫描到的AP列表 (MAC和RSSI)
    输出: 设备的估计位置
    """
    try:
        ap_scan_data = data.ap_scan

        if not ap_scan_data:
            raise HTTPException(status_code=400, detail="缺少AP扫描数据")

        # 验证RSSI值并记录接收到的数据
        logger.info(f"🔍 收到定位请求:")
        logger.info(f"   设备ID: {data.device_id}")
        logger.info(f"   扫描AP数量: {len(ap_scan_data)}")

        # 打印所有收到的AP
        for mac, rssi in ap_scan_data.items():
            if not isinstance(rssi, (int, float)):
                raise HTTPException(status_code=400, detail=f"AP {mac} 的RSSI值必须是数字")

            # 检查数据库中是否有这个AP
            ap_info = ap_database.get_ap(mac)
            status = "✅ 在数据库中" if ap_info else "❌ 不在数据库中"
            logger.info(f"   AP: {mac} = {rssi} dBm ({status})")

        # 选择定位算法
        method = data.method

        if method == 'weighted':
            # 加权质心算法
            result = device_localizer.weighted_centroid_localization(ap_scan_data)
        else:
            # 三边测量算法
            result = device_localizer.trilateration_localization(ap_scan_data)

        if result:
            # 打印定位结果
            logger.info(f"📍 定位成功:")
            logger.info(f"   位置: {result['latitude']:.6f}, {result['longitude']:.6f}")
            logger.info(f"   算法: {result['method']}")
            logger.info(f"   置信度: {result['confidence']:.2f}")
            logger.info(f"   有效AP数: {result['valid_ap_count']}")

            # 如果是实时数据，通过WebSocket推送
            device_id = data.device_id or "unknown"
            if data.mode == 'realtime' and device_id != "unknown":
                # 存储设备轨迹
                if device_id not in device_trajectories:
                    device_trajectories[device_id] = []

                timestamp = data.timestamp or datetime.now().isoformat()
                trajectory_point = {
                    'latitude': result['latitude'],
                    'longitude': result['longitude'],
                    'timestamp': timestamp,
                    'confidence': result['confidence'],
                    'method': result['method'],
                    'ap_count': result.get('valid_ap_count', 0)
                }

                device_trajectories[device_id].append(trajectory_point)
                if len(device_trajectories[device_id]) > 100:
                    device_trajectories[device_id] = device_trajectories[device_id][-100:]

                # 存储最新位置
                latest_device_positions[device_id] = {
                    'latitude': result['latitude'],
                    'longitude': result['longitude'],
                    'timestamp': timestamp,
                    'confidence': result['confidence'],
                    'method': result['method']
                }

                # 通过WebSocket推送到前端
                await manager.broadcast({
                    'type': 'realtime_location_update',
                    'device_id': device_id,
                    'location': {
                        'latitude': result['latitude'],
                        'longitude': result['longitude']
                    },
                    'confidence': result['confidence'],
                    'method': result['method'],
                    'timestamp': timestamp,
                    'ap_count': result.get('valid_ap_count', 0),
                    'total_aps': len(ap_scan_data)
                })
                logger.info(f"📡 已推送实时位置到WebSocket: {device_id}")

            # 生成可视化数据
            if 'used_aps' in result:
                visualization = device_localizer.visualize_localization(
                    result['used_aps'],
                    {'latitude': result['latitude'], 'longitude': result['longitude']}
                )
                result['visualization'] = visualization

            return {
                'success': True,
                'result': result
            }
        else:
            error_msg = "无法估计设备位置。请确保AP在数据库中。"
            logger.error(f"❌ {error_msg}")
            logger.info(f"   数据库中的AP数量: {len(ap_database.ap_data)}")

            if ap_database.ap_data:
                logger.info(f"   数据库中的AP示例: {list(ap_database.ap_data.keys())[:5]}")

            raise HTTPException(status_code=404, detail=error_msg)

    except HTTPException:
        raise
    except Exception as e:
        error_msg = f'定位失败: {str(e)}'
        logger.error(f"❌ {error_msg}")
        import traceback
        traceback.print_exc()
        raise HTTPException(status_code=500, detail=error_msg)

@app.get("/api/aps")
async def get_ap_list():
    """获取AP列表"""
    aps = ap_database.get_all_aps()

    # 转换为列表形式
    ap_list = []
    for mac, info in aps.items():
        ap_list.append({
            'mac': mac,
            'latitude': info['latitude'],
            'longitude': info['longitude'],
            'avg_rssi': info.get('avg_rssi', -70),
            'sample_count': info.get('sample_count', 0)
        })

    return {
        'success': True,
        'aps': ap_list,
        'count': len(ap_list)
    }

@app.get("/api/aps/nearby")
async def get_nearby_aps(lat: float, lon: float, radius: float = 0.5):
    """获取附近AP"""
    if lat is None or lon is None:
        raise HTTPException(status_code=400, detail="需要提供经纬度参数")

    nearby_aps = ap_database.search_aps_by_location(lat, lon, radius)

    return {
        'success': True,
        'aps': nearby_aps,
        'count': len(nearby_aps),
        'center': {'latitude': lat, 'longitude': lon},
        'radius_km': radius
    }

@app.get("/api/aps/{mac}")
async def get_ap_info(mac: str):
    """获取特定AP的信息"""
    ap_info = ap_database.get_ap(mac)

    if ap_info:
        return {
            'success': True,
            'ap': ap_info
        }
    else:
        raise HTTPException(status_code=404, detail=f"未找到AP: {mac}")

@app.get("/api/system-stats")
async def get_system_stats():
    """获取系统统计信息"""
    aps = ap_database.get_all_aps()

    # 计算平均坐标（中心点）
    if aps:
        avg_lat = sum(ap['latitude'] for ap in aps.values()) / len(aps)
        avg_lon = sum(ap['longitude'] for ap in aps.values()) / len(aps)
    else:
        avg_lat = 48.8461
        avg_lon = 2.3567

    # 添加实时设备信息
    active_device_count = len(active_devices)
    latest_positions_count = len(latest_device_positions)

    return {
        'success': True,
        'ap_count': len(aps),
        'center': {'latitude': avg_lat, 'longitude': avg_lon},
        'system_status': '运行正常',
        'realtime_stats': {
            'active_devices': active_device_count,
            'latest_positions': latest_positions_count,
            'trajectory_devices': len(device_trajectories)
        }
    }

@app.get("/api/test-data")
async def get_test_data():
    """获取测试数据"""
    aps = ap_database.get_all_aps()

    # 创建测试AP扫描数据
    test_scan_data = {}

    if aps:
        # 取前5个AP作为测试数据
        for i, (mac, info) in enumerate(list(aps.items())[:5]):
            # 为每个AP生成一个随机的当前RSSI值（在平均RSSI附近波动）
            avg_rssi = info.get('avg_rssi', -70)
            current_rssi = avg_rssi + (np.random.random() - 0.5) * 10
            test_scan_data[mac] = round(current_rssi, 1)

    return {
        'success': True,
        'test_scan_data': test_scan_data,
        'ap_count': len(test_scan_data)
    }

# ============ 新增的实时定位功能 ============

@app.get("/realtime", response_class=HTMLResponse)
async def realtime_dashboard(request: Request):
    """实时监控仪表板"""
    return templates.TemplateResponse("index.html", {"request": request})

@app.post("/api/realtime/process")
async def process_realtime_data(data: RealtimeData):
    """处理实时数据（Node-RED调用）"""
    try:
        device_id = data.device_id or f'device_{int(time.time())}'
        ap_scan_data = data.ap_scan
        method = data.method or 'trilateration'
        timestamp = data.timestamp or datetime.now().isoformat()

        logger.info(f"📡 收到实时数据 - 设备: {device_id}, AP数量: {len(ap_scan_data)}")

        # 更新活跃设备
        active_devices[device_id] = {
            'last_seen': datetime.now().isoformat(),
            'ap_count': len(ap_scan_data),
            'timestamp': timestamp
        }

        # 执行定位
        if method == 'weighted':
            result = device_localizer.weighted_centroid_localization(ap_scan_data)
        else:
            result = device_localizer.trilateration_localization(ap_scan_data)

        if result:
            # 添加设备信息
            result['device_id'] = device_id
            result['timestamp'] = timestamp

            # 存储轨迹
            if device_id not in device_trajectories:
                device_trajectories[device_id] = []

            trajectory_point = {
                'latitude': result['latitude'],
                'longitude': result['longitude'],
                'timestamp': timestamp,
                'confidence': result['confidence'],
                'method': result['method'],
                'ap_count': result.get('valid_ap_count', 0)
            }

            device_trajectories[device_id].append(trajectory_point)
            if len(device_trajectories[device_id]) > 100:
                device_trajectories[device_id] = device_trajectories[device_id][-100:]

            # 存储最新位置
            latest_device_positions[device_id] = {
                'latitude': result['latitude'],
                'longitude': result['longitude'],
                'timestamp': timestamp,
                'confidence': result['confidence'],
                'method': result['method'],
                'ap_count': result.get('valid_ap_count', 0)
            }

            # 通过WebSocket推送到前端
            await manager.broadcast({
                'type': 'realtime_location_update',
                'device_id': device_id,
                'location': {
                    'latitude': result['latitude'],
                    'longitude': result['longitude']
                },
                'confidence': result['confidence'],
                'method': result['method'],
                'timestamp': timestamp,
                'ap_count': result.get('valid_ap_count', 0),
                'total_aps': len(ap_scan_data)
            })

            logger.info(f"📍 实时定位成功: {device_id} -> {result['latitude']:.6f}, {result['longitude']:.6f}")

            return {
                'success': True,
                'message': f'实时定位成功: {device_id}',
                'location': result
            }
        else:
            raise HTTPException(status_code=400, detail="无法计算位置（AP数量不足或不在数据库中）")

    except HTTPException:
        raise
    except Exception as e:
        logger.error(f"❌ 处理实时数据失败: {e}")
        import traceback
        traceback.print_exc()
        raise HTTPException(status_code=500, detail=str(e))

@app.get("/api/realtime/devices")
async def get_realtime_devices():
    """获取所有实时设备信息"""
    return {
        'success': True,
        'devices': active_devices,
        'count': len(active_devices),
        'timestamp': datetime.now().isoformat()
    }

@app.get("/api/realtime/trajectory/{device_id}")
async def get_device_trajectory(device_id: str):
    """获取设备轨迹"""
    trajectory = device_trajectories.get(device_id, [])
    return {
        'success': True,
        'device_id': device_id,
        'trajectory': trajectory,
        'count': len(trajectory),
        'timestamp': datetime.now().isoformat()
    }

@app.post("/api/realtime/clear-trajectory/{device_id}")
async def clear_device_trajectory(device_id: str):
    """清除设备轨迹"""
    if device_id in device_trajectories:
        device_trajectories[device_id] = []

    # 通过WebSocket通知前端
    await manager.broadcast({
        'type': 'trajectory_cleared',
        'device_id': device_id,
        'message': '轨迹已清除',
        'timestamp': datetime.now().isoformat()
    })

    return {
        'success': True,
        'message': f'设备 {device_id} 的轨迹已清除'
    }

@app.get("/api/realtime/latest-positions")
async def get_latest_positions():
    """获取所有设备的最新位置"""
    return {
        'success': True,
        'positions': latest_device_positions,
        'count': len(latest_device_positions),
        'timestamp': datetime.now().isoformat()
    }

# ============ WebSocket端点 ============

@app.websocket("/ws")
async def websocket_endpoint(websocket: WebSocket):
    await manager.connect(websocket)
    try:
        # 发送连接成功消息
        await websocket.send_json({
            'type': 'connected',
            'message': '已连接到实时定位系统',
            'timestamp': datetime.now().isoformat(),
            'system_status': 'running',
            'active_devices': len(active_devices)
        })

        while True:
            # 接收消息
            data = await websocket.receive_json()
            message_type = data.get('type')

            if message_type == 'get_trajectory':
                # 获取设备轨迹
                device_id = data.get('device_id', 'default')
                trajectory = device_trajectories.get(device_id, [])

                await websocket.send_json({
                    'type': 'trajectory_data',
                    'device_id': device_id,
                    'trajectory': trajectory,
                    'count': len(trajectory),
                    'timestamp': datetime.now().isoformat()
                })

            elif message_type == 'get_active_devices':
                # 获取活跃设备列表
                await websocket.send_json({
                    'type': 'active_devices',
                    'devices': active_devices,
                    'count': len(active_devices),
                    'timestamp': datetime.now().isoformat()
                })

            elif message_type == 'get_latest_positions':
                # 获取所有设备的最新位置
                await websocket.send_json({
                    'type': 'latest_positions',
                    'positions': latest_device_positions,
                    'timestamp': datetime.now().isoformat()
                })

            elif message_type == 'set_method':
                # 设置定位算法
                method = data.get('method', 'trilateration')
                logger.info(f"⚙️  设置定位算法为: {method}")

                await websocket.send_json({
                    'type': 'method_changed',
                    'method': method,
                    'message': f'定位算法已设置为: {method}',
                    'timestamp': datetime.now().isoformat()
                })

    except WebSocketDisconnect:
        manager.disconnect(websocket)
    except Exception as e:
        logger.error(f"WebSocket错误: {e}")
        manager.disconnect(websocket)

# ============ 定时清理任务 ============

async def cleanup_inactive_devices():
    """清理不活跃的设备"""
    current_time = datetime.now()
    inactive_devices = []

    for device_id, device_info in list(active_devices.items()):
        last_seen_str = device_info.get('last_seen')
        if last_seen_str:
            last_seen = datetime.fromisoformat(last_seen_str.replace('Z', '+00:00'))
            if (current_time - last_seen).total_seconds() > 600:  # 10分钟不活跃
                inactive_devices.append(device_id)

    for device_id in inactive_devices:
        del active_devices[device_id]
        logger.info(f"🧹 清理不活跃设备: {device_id}")

async def cleanup_task():
    """定时清理任务（每5分钟运行一次）"""
    while True:
        await asyncio.sleep(300)  # 5分钟
        try:
            await cleanup_inactive_devices()
        except Exception as e:
            logger.error(f"清理设备时出错: {e}")

# ============ 主函数 ============

if __name__ == "__main__":
    # 创建必要的目录
    os.makedirs("templates", exist_ok=True)
    os.makedirs("static", exist_ok=True)

    # 运行FastAPI应用
    uvicorn.run(
        "api_server:app",
        host="0.0.0.0",
        port=5000,
        reload=True,
        log_level="info"
    )