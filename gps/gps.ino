#include "WiFi.h"
#include <ArduinoJson.h>
#include <HardwareSerial.h>
#include "SPIFFS.h"

// LoRa-E5 硬件串口配置
HardwareSerial loraSerial(2); // 使用UART2

// LoRaWAN 配置
const String LORAWAN_APP_EUI = "0000000000000000";    // TTN V3使用全零
const String LORAWAN_DEV_EUI = "70B3D57ED0073261";    // 您的设备DevEui
const String LORAWAN_APP_KEY = "13166D89127711F3957C406D4F3914D6";

// 系统状态
enum SystemState {
  STATE_IDLE,
  STATE_WIFI_SCANNING,
  STATE_LORA_SENDING,
  STATE_LORA_JOINING,
  STATE_LORA_JOIN_RETRY,
  STATE_REALTIME_SCANNING
};

SystemState currentState = STATE_IDLE;

// 需要过滤的WiFi网络关键词
const String FILTERED_KEYWORDS[] = {
  "eduroam", "iPhone", "Xiaomi", "Galaxy", "Hotspot", 
  "HUAWEI", "OPPO", "vivo", "MiFi", "MIFI", "hotspot",
  "AndroidAP", "iPhone", "iPad" ,"Redmi","realme"
};
const int FILTERED_COUNT = 16;

unsigned long scanCount = 0;
String currentLocation = "";
unsigned long lastStateChange = 0;
const unsigned long STATE_TIMEOUT = 120000; // 120秒超时（加入网络需要时间）
int joinRetryCount = 0;
const int MAX_JOIN_RETRY = 5; // 最大重试次数
bool isLoRaJoined = false; // 记录是否已成功加入网络

// CSV文件路径
const char* CSV_FILE_PATH = "/wifi_data.csv";
const char* SCAN_COUNT_FILE = "/scan_count.txt";

// 统一的数据结构
struct APData {
  String mac;
  int rssi;
  String location;
  String ssid;
  int channel;
};

// 实时测量模式相关
bool isRealtimeMode = false;
unsigned long realtimeInterval = 10000; // 默认10秒间隔
unsigned long lastRealtimeScan = 0;
int realtimeAPCount = 2; // 每次发送的AP数量
String realtimeMethod = "trilateration"; // 定位算法

void setup() {
  Serial.begin(115200);
  
  // 初始化状态变量
  isLoRaJoined = false;
  currentState = STATE_IDLE;
  joinRetryCount = 0;
  
  // 初始化LoRa串口
  loraSerial.begin(9600, SERIAL_8N1, 16, 17); // RX=16, TX=17
  
  // 初始化WiFi
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  delay(1000);
  
  // 初始化SPIFFS文件系统
  if(!SPIFFS.begin(true)){
    Serial.println("❌ SPIFFS初始化失败!");
    return;
  }
  
  // 加载扫描计数
  scanCount = loadScanCount();
  
  Serial.println("\n🎯 WiFi扫描与LoRaWAN传输系统");
  Serial.println("================================");
  
  // 自动初始化LoRa-E5模块并加入网络
  autoInitLoRa();
  
  printMainMenu();
}

// 修改 loop 函数中的超时处理
// 修改loop函数，确保实时模式能持续运行
void loop() {
  // 处理状态超时
  if (millis() - lastStateChange > STATE_TIMEOUT && currentState != STATE_IDLE) {
    if (currentState == STATE_LORA_JOINING || currentState == STATE_LORA_JOIN_RETRY) {
      // 加入网络超时处理
      if (joinRetryCount < MAX_JOIN_RETRY) {
        joinRetryCount++;
        Serial.println("🔄 加入超时，尝试重新加入 (" + String(joinRetryCount) + "/" + String(MAX_JOIN_RETRY) + ")");
        currentState = STATE_LORA_JOIN_RETRY;
        lastStateChange = millis();
        sendATCommand("AT+JOIN");
      } else {
        Serial.println("❌ 加入网络失败，已达到最大重试次数");
        currentState = STATE_IDLE;
        joinRetryCount = 0;
        printMainMenu();
      }
    } else if (currentState == STATE_LORA_SENDING && isRealtimeMode) {
      // 实时模式下发送超时，返回实时扫描状态
      Serial.println("⚠️  发送超时，返回实时扫描");
      currentState = STATE_REALTIME_SCANNING;
      lastStateChange = millis();
    } else if (currentState == STATE_LORA_SENDING) {
      Serial.println("❌ 发送超时，返回空闲状态");
      currentState = STATE_IDLE;
      printMainMenu();
    } else {
      Serial.println("❌ 操作超时，返回空闲状态");
      currentState = STATE_IDLE;
      printMainMenu();
    }
  }
  
  // 处理LoRa模块响应
  checkLoRaResponse();
  
  // 处理用户输入
  if (Serial.available()) {
    handleSerialInput();
  }

  // 如果是实时模式，执行实时扫描
  if (isRealtimeMode && currentState == STATE_REALTIME_SCANNING) {
    performRealtimeScan();
  }
  
  delay(100);
}

// ==================== 自动初始化LoRa ====================

void autoInitLoRa() {
  Serial.println("🚀 自动初始化LoRa模块...");
  
  // 初始化LoRa-E5模块
  initLoRaModule();
  
  // 设置设备参数
  setDeviceParameters();
  
  // 加入LoRaWAN网络
  joinLoRaNetwork();
}

// ==================== SPIFFS文件系统操作 ====================

unsigned long loadScanCount() {
  if(SPIFFS.exists(SCAN_COUNT_FILE)){
    File file = SPIFFS.open(SCAN_COUNT_FILE, "r");
    if(file){
      String countStr = file.readString();
      file.close();
      return countStr.toInt();
    }
  }
  return 0;
}

void saveScanCount(unsigned long count) {
  File file = SPIFFS.open(SCAN_COUNT_FILE, "w");
  if(file){
    file.print(count);
    file.close();
  }
}

void initCSVFile() {
  // 如果CSV文件不存在，创建并写入表头
  if(!SPIFFS.exists(CSV_FILE_PATH)){
    File file = SPIFFS.open(CSV_FILE_PATH, "w");
    if(file){
      file.println("ScanID,Location,SSID,MAC,RSSI,Channel,Timestamp");
      file.close();
      Serial.println("✅ 创建CSV文件并写入表头");
    } else {
      Serial.println("❌ 创建CSV文件失败");
    }
  }
}

void saveNetworkToCSV(unsigned long scanID, String location, String ssid, String mac, int rssi, int channel) {
  initCSVFile(); // 确保CSV文件存在
  
  File file = SPIFFS.open(CSV_FILE_PATH, "a");
  if(file){
    String timestamp = getTimestamp();
    String line = String(scanID) + "," + 
                  location + "," + 
                  ssid + "," + 
                  mac + "," + 
                  String(rssi) + "," + 
                  String(channel) + "," + 
                  timestamp;
    file.println(line);
    file.close();
  } else {
    Serial.println("❌ 无法打开CSV文件进行写入");
  }
}

int countTotalNetworks() {
  if(!SPIFFS.exists(CSV_FILE_PATH)) return 0;
  
  File file = SPIFFS.open(CSV_FILE_PATH, "r");
  if(!file) return 0;
  
  int count = -1; // 减去表头
  while(file.available()){
    file.readStringUntil('\n');
    count++;
  }
  file.close();
  
  return count > 0 ? count : 0;
}

int countUniqueLocations() {
  if(!SPIFFS.exists(CSV_FILE_PATH)) return 0;
  
  File file = SPIFFS.open(CSV_FILE_PATH, "r");
  if(!file) return 0;
  
  // 跳过表头
  file.readStringUntil('\n');
  
  String locations[100];
  int locationCount = 0;
  
  while(file.available()){
    String line = file.readStringUntil('\n');
    if(line.length() > 0){
      int firstComma = line.indexOf(',');
      int secondComma = line.indexOf(',', firstComma + 1);
      String location = line.substring(firstComma + 1, secondComma);
      
      bool found = false;
      for(int i = 0; i < locationCount; i++){
        if(locations[i] == location){
          found = true;
          break;
        }
      }
      
      if(!found && locationCount < 100){
        locations[locationCount++] = location;
      }
    }
  }
  
  file.close();
  return locationCount;
}

// ==================== LoRa模块通信 ====================

void initLoRaModule() {
  Serial.println("📡 初始化LoRa-E5模块...");
  
  // 重置模块
  sendATCommand("AT+RESET");
  delay(3000);
  
  // 设置模式为LWOTAA
  sendATCommand("AT+MODE=LWOTAA");
  
  // 设置区域为EU868
  sendATCommand("AT+DR=EU868");
  
  // 设置数据速率
  sendATCommand("AT+DR=DR0"); // SF12 BW125 - 最远距离但最慢
  
  Serial.println("✅ LoRa-E5模块基础初始化完成");
}

void sendATCommand(String command) {
  Serial.println("➡️  发送: " + command);
  loraSerial.println(command);
  
  // 根据命令类型设置不同的延迟
  if (command.startsWith("AT+JOIN")) {
    delay(5000); // 加入命令需要更长时间
  } else {
    delay(1000);
  }
  
  // 读取响应
  String response = "";
  unsigned long startTime = millis();
  unsigned long timeout = command.startsWith("AT+JOIN") ? 10000 : 5000; // 加入命令超时更长
  
  while (millis() - startTime < timeout) {
    if (loraSerial.available()) {
      response += loraSerial.readString();
    }
    delay(100);
  }
  
  if (response.length() > 0) {
    Serial.println("⬅️  响应: " + response);
    
    // 检查是否包含连接成功的响应
    if (response.indexOf("Joined") >= 0 || response.indexOf("joined") >= 0) {
      isLoRaJoined = true;
    }
  } else {
    Serial.println("❌ 无响应");
  }
}

// 修改 checkLoRaResponse 函数，当在实时模式下发送完成时，返回实时扫描状态
void checkLoRaResponse() {
  if (loraSerial.available()) {
    String response = loraSerial.readString();
    Serial.println("📨 LoRa响应: " + response);
    
    // 处理加入网络响应
    if (response.indexOf("Joined") >= 0 || response.indexOf("joined") >= 0) {
      Serial.println("🎉 LoRaWAN网络连接成功！");
      isLoRaJoined = true;
      joinRetryCount = 0;
      if (currentState == STATE_LORA_JOINING || currentState == STATE_LORA_JOIN_RETRY) {
        currentState = STATE_IDLE;
        printMainMenu();
      }
    }
    
    // 处理发送成功响应
    if (response.indexOf("Done") >= 0 || response.indexOf("OK") >= 0) {
      Serial.println("✅ 数据发送成功");
      if (currentState == STATE_LORA_SENDING) {
        if (isRealtimeMode) {
          // 实时模式下，发送完成后返回实时扫描状态
          currentState = STATE_REALTIME_SCANNING;
          // 更新发送完成时间，但保持lastRealtimeScan不变以确保扫描间隔
          Serial.println("🔄 发送完成，等待下次扫描");
        } else {
          currentState = STATE_IDLE;
          printMainMenu();
        }
      }
    }
    
    // 处理错误响应
    if (response.indexOf("ERR") >= 0 || response.indexOf("failed") >= 0) {
      Serial.println("❌ LoRa模块错误");
      if (currentState == STATE_LORA_SENDING && isRealtimeMode) {
        // 实时模式下发送错误，返回实时扫描状态
        currentState = STATE_REALTIME_SCANNING;
        Serial.println("🔄 发送失败，继续扫描");
      }
    }
  }
}

// ==================== 用户界面处理 ====================

void handleSerialInput() {
  String input = Serial.readStringUntil('\n');
  input.trim();
  
  if (input.length() > 0) {
    // 在实时模式下，只响应停止命令和配置命令
    if (isRealtimeMode) {
      if (input == "stop") {
        stopRealtimeMode();
      } else if (input == "rt") {
        configureRealtimeMode();
      } else if (input == "status") {
        Serial.println("📊 实时模式状态:");
        Serial.println("   扫描次数: " + String(scanCount));
        Serial.println("   下次扫描: " + String((lastRealtimeScan + realtimeInterval - millis()) / 1000) + "秒后");
        Serial.println("   LoRa状态: " + String(isLoRaJoined ? "已连接" : "未连接"));
      } else {
        Serial.println("⚠️  实时模式运行中，输入 'stop' 停止，'rt' 配置，'status' 查看状态");
      }
      return;
    }
    
    // 非实时模式下的命令处理（保持原有代码）
    if (input == "m") {
      printMainMenu();
    } else if (input == "s") {
      setLocationAndScan();
    } else if (input == "l") {
      listStoredData();
    } else if (input == "c") {
      clearAllData();
    } else if (input == "f") {
      showFilterSettings();
    } else if (input == "d") {
      deleteLocationData();
    } else if (input == "i") {
      showDatabaseInfo();
    } else if (input == "t") {
      sendDataViaLoRa();
    } else if (input == "j") {
      joinLoRaNetwork();
    } else if (input == "1") {
      setDeviceParameters();
    } else if (input == "check") {
      checkModuleStatus();
    } else if (input == "status") {
      checkLoRaStatus();
    } else if (input == "r") {
      startRealtimeMode();
    } else if (input == "rt") {
      configureRealtimeMode();
    } else {
      Serial.println("❌ 未知命令，输入 'm' 显示菜单");
    }
  }
}

void printMainMenu() {
  Serial.println("\n📋 主菜单:");
  Serial.println("-----------");
  Serial.println(" s - 设置位置并开始WiFi扫描");
  Serial.println(" l - 列出已存储的WiFi数据");
  Serial.println(" d - 删除特定位置数据");
  Serial.println(" c - 清空整个数据库");
  Serial.println(" i - 显示数据库信息");
  Serial.println(" f - 显示WiFi过滤设置");
  Serial.println(" 1 - 设置LoRa设备参数");
  Serial.println(" j - 加入LoRaWAN网络");
  Serial.println(" t - 通过LoRaWAN发送WiFi数据");
  Serial.println(" check - 检查LoRa模块状态");
  Serial.println(" status - 检查LoRaWAN连接状态");
  Serial.println(" r - 启动实时测量模式");
  Serial.println(" rt - 配置实时测量模式");
  Serial.println(" stop - 停止实时测量模式");
  Serial.println(" m - 显示此菜单");
  
  showDatabaseStats();
  Serial.println("\n💡 系统已自动初始化LoRa模块");
  Serial.println("💡 输入命令:");
}

void showDatabaseStats() {
  unsigned long totalScans = scanCount;
  int totalNetworks = countTotalNetworks();
  
  Serial.println("\n📊 系统状态:");
  Serial.println("   总扫描次数: " + String(totalScans));
  Serial.println("   总网络记录: " + String(totalNetworks));
  Serial.println("   存储位置数: " + String(countUniqueLocations()));
  Serial.println("   LoRaWAN状态: " + String(isLoRaJoined ? "已连接" : "未连接"));
  Serial.println("   实时模式: " + String(isRealtimeMode ? "运行中" : "停止"));
  Serial.println("   系统状态: " + getStateString(currentState));
}

String getStateString(SystemState state) {
  switch(state) {
    case STATE_IDLE: return "空闲";
    case STATE_WIFI_SCANNING: return "WiFi扫描中";
    case STATE_LORA_SENDING: return "LoRa发送中";
    case STATE_LORA_JOINING: return "LoRa连接中";
    case STATE_LORA_JOIN_RETRY: return "LoRa重试连接中";
    case STATE_REALTIME_SCANNING: return "实时测量模式";
    default: return "未知";
  }
}

// ==================== LoRaWAN传输功能 ====================

void checkLoRaStatus() {
  Serial.println("🔍 检查LoRaWAN连接状态...");
  
  // 发送状态检查命令
  sendATCommand("AT+JOIN?");
  
  // 显示当前系统记录的状态
  if (isLoRaJoined) {
    Serial.println("✅ 系统记录: LoRaWAN已连接");
  } else {
    Serial.println("❌ 系统记录: LoRaWAN未连接");
    Serial.println("💡 使用 'j' 命令加入网络");
  }
}

void setDeviceParameters() {
  Serial.println("\n⚙️ 设置LoRa设备参数...");
  
  // 设置DevEui（关键参数）
  sendATCommand("AT+ID=DevEui," + LORAWAN_DEV_EUI);
  
  // 设置AppEui（TTN V3使用全零）
  sendATCommand("AT+ID=AppEui," + LORAWAN_APP_EUI);
  
  // 设置AppKey
  sendATCommand("AT+KEY=APPKEY," + LORAWAN_APP_KEY);
  
  // 验证设置
  Serial.println("🔍 验证设备参数:");
  sendATCommand("AT+ID");
  
  Serial.println("✅ 设备参数设置完成");
}

void joinLoRaNetwork() {
  Serial.println("\n🔗 加入LoRaWAN网络...");
  currentState = STATE_LORA_JOINING;
  lastStateChange = millis();
  joinRetryCount = 0;
  
  // 使用加入命令
  sendATCommand("AT+JOIN");
  
  Serial.println("⏳ 加入过程可能需要1-2分钟，请耐心等待...");
  Serial.println("💡 系统会自动重试最多" + String(MAX_JOIN_RETRY) + "次");
  Serial.println("💡 在TTN控制台的Live Data中查看是否成功");
}

void sendDataViaLoRa() {
  // 先检查连接状态
  if (!isLoRaJoined) {
    Serial.println("❌ LoRaWAN未连接，请先执行 'j' 命令加入网络");
    return;
  }
  
  Serial.println("✅ LoRaWAN连接状态正常");
  
  int totalNetworks = countTotalNetworks();
  if (totalNetworks == 0) {
    Serial.println("❌ 数据库为空，无数据可发送");
    return;
  }
  
  // 选择要发送的扫描数据
  Serial.println("💡 选择要发送的数据:");
  Serial.println("  n - 发送最新扫描的前2个最强AP");
  Serial.println("  a - 发送所有位置数据（每个位置前2个最强AP）");
  Serial.print(">> ");
  
  // 等待用户选择
  unsigned long startTime = millis();
  while (!Serial.available() && millis() - startTime < 10000) {
    delay(100);
  }
  
  if (!Serial.available()) {
    Serial.println("❌ 选择超时");
    return;
  }
  
  String choice = Serial.readStringUntil('\n');
  choice.trim();
  
  if (choice == "n") {
    sendLatestScanTop2APs();
  } else if (choice == "a") {
    sendAllLocationsTop2APs();
  } else {
    Serial.println("❌ 无效选择");
  }
}

// ==================== 数据读取和处理函数 ====================

unsigned long findMaxScanID() {
  if(!SPIFFS.exists(CSV_FILE_PATH)) return 0;
  
  File file = SPIFFS.open(CSV_FILE_PATH, "r");
  if(!file) return 0;
  
  unsigned long maxScanID = 0;
  while(file.available()){
    String line = file.readStringUntil('\n');
    if(line.length() > 0 && line.indexOf("ScanID") == -1){
      int firstComma = line.indexOf(',');
      if(firstComma != -1){
        unsigned long scanID = line.substring(0, firstComma).toInt();
        if(scanID > maxScanID) maxScanID = scanID;
      }
    }
  }
  file.close();
  
  return maxScanID;
}

int getAllLocations(String locations[], int maxCount) {
  if(!SPIFFS.exists(CSV_FILE_PATH)) return 0;
  
  File file = SPIFFS.open(CSV_FILE_PATH, "r");
  if(!file) return 0;
  
  file.readStringUntil('\n'); // 跳过表头
  
  int locationCount = 0;
  while(file.available() && locationCount < maxCount){
    String line = file.readStringUntil('\n');
    if(line.length() > 0){
      int firstComma = line.indexOf(',');
      int secondComma = line.indexOf(',', firstComma + 1);
      String location = line.substring(firstComma + 1, secondComma);
      
      bool found = false;
      for(int i = 0; i < locationCount; i++){
        if(locations[i] == location){
          found = true;
          break;
        }
      }
      
      if(!found){
        locations[locationCount++] = location;
      }
    }
  }
  file.close();
  
  return locationCount;
}

// 修复：添加默认参数值
int readAPsFromCSV(APData apList[], int maxCount, unsigned long targetScanID = 0, String targetLocation = "") {
  if(!SPIFFS.exists(CSV_FILE_PATH)) return 0;
  
  File file = SPIFFS.open(CSV_FILE_PATH, "r");
  if(!file) return 0;
  
  file.readStringUntil('\n'); // 跳过表头
  
  int apCount = 0;
  while(file.available() && apCount < maxCount){
    String line = file.readStringUntil('\n');
    if(line.length() > 0){
      int commas[6];
      int commaCount = 0;
      for(int i = 0; i < line.length() && commaCount < 6; i++){
        if(line.charAt(i) == ','){
          commas[commaCount++] = i;
        }
      }
      
      if(commaCount >= 5){
        unsigned long scanID = line.substring(0, commas[0]).toInt();
        String location = line.substring(commas[0] + 1, commas[1]);
        String ssid = line.substring(commas[1] + 1, commas[2]);
        String mac = line.substring(commas[2] + 1, commas[3]);
        int rssi = line.substring(commas[3] + 1, commas[4]).toInt();
        int channel = line.substring(commas[4] + 1, commas[5]).toInt();
        
        // 根据条件筛选
        bool shouldInclude = true;
        if(targetScanID > 0 && scanID != targetScanID) shouldInclude = false;
        if(targetLocation.length() > 0 && location != targetLocation) shouldInclude = false;
        
        if(shouldInclude){
          apList[apCount].mac = mac;
          apList[apCount].rssi = rssi;
          apList[apCount].location = location;
          apList[apCount].ssid = ssid;
          apList[apCount].channel = channel;
          apCount++;
        }
      }
    }
  }
  file.close();
  
  return apCount;
}

// ==================== 数据发送函数 ====================

String buildMinimalAPData(APData apList[], int apCount, int maxAPs, bool includeLocation, bool includeTimestamp) {
  // 按RSSI从强到弱排序
  for(int i = 0; i < apCount - 1; i++){
    for(int j = i + 1; j < apCount; j++){
      if(apList[i].rssi < apList[j].rssi){
        APData temp = apList[i];
        apList[i] = apList[j];
        apList[j] = temp;
      }
    }
  }
  
  // 只取前maxAPs个最强的AP
  int sendCount = (apCount < maxAPs) ? apCount : maxAPs;
  
  // 构建极简数据
  String minimalData = "";
  
  // 添加位置标识
  if(includeLocation && apCount > 0) {
    minimalData += getLocationCode(apList[0].location) + "|";
  }
  
  // 添加AP数据
  for(int i = 0; i < sendCount; i++){
    String cleanMAC = apList[i].mac;
    cleanMAC.replace(":", "");
    minimalData += cleanMAC + "," + String(apList[i].rssi);
    if(i < sendCount - 1) minimalData += ";";
  }
  
  // 添加时间戳
  if(includeTimestamp) {
    minimalData += "|" + getShortTimestamp();
  }
  
  return minimalData;
}

void sendLatestScanTop2APs() {
  APData apList[20];
  
  // 找出最大ScanID
  unsigned long maxScanID = findMaxScanID();
  if(maxScanID == 0) {
    Serial.println("❌ 未找到扫描数据");
    return;
  }
  
  // 修复：提供所有必需的参数
  int apCount = readAPsFromCSV(apList, 20, maxScanID, "");
  if(apCount == 0){
    Serial.println("❌ 未找到AP数据");
    return;
  }
  
  // 构建数据
  String minimalData = buildMinimalAPData(apList, apCount, 2, false, true);
  
  Serial.println("📦 极简数据格式:");
  Serial.println(minimalData);
  Serial.println("📏 数据长度: " + String(minimalData.length()) + " 字符");
  
  // 长度控制
  if(minimalData.length() > 50){
    Serial.println("⚠️  数据超过50字符，去掉时间戳...");
    minimalData = minimalData.substring(0, minimalData.lastIndexOf('|'));
    Serial.println("📦 精简数据: " + minimalData);
  }
  
  sendDataViaLoRaRaw(minimalData);
}

void sendAllLocationsTop2APs() {
  Serial.println("🔄 发送所有位置数据（每个位置前2个最强AP）...");
  
  // 获取所有位置
  String locations[100];
  int locationCount = getAllLocations(locations, 100);
  
  if(locationCount == 0){
    Serial.println("❌ 未找到位置数据");
    return;
  }
  
  // 对每个位置发送前2个最强AP
  for(int locIndex = 0; locIndex < locationCount; locIndex++){
    APData apList[20];
    int apCount = readAPsFromCSV(apList, 20, 0, locations[locIndex]);
    
    if(apCount > 0){
      String minimalData = buildMinimalAPData(apList, apCount, 2, true, true);
      
      Serial.println("\n📍 位置: " + locations[locIndex]);
      Serial.println("📦 数据: " + minimalData);
      Serial.println("📏 长度: " + String(minimalData.length()) + " 字符");
      
      // 长度控制
      if(minimalData.length() > 50){
        Serial.println("⚠️  数据超过50字符，去掉时间戳...");
        minimalData = minimalData.substring(0, minimalData.lastIndexOf('|'));
        Serial.println("📦 精简数据: " + minimalData);
      }
      
      sendDataViaLoRaRaw(minimalData);
      
      // 发送间隔
      if(locIndex < locationCount - 1){
        delay(10000);
      }
    }
  }
  
  Serial.println("✅ 所有位置数据发送完成");
}

// ==================== 辅助函数 ====================

// 修复：使用三元运算符替代min函数
String getLocationCode(String location) {
  int len = location.length();
  return location.substring(0, len > 3 ? 3 : len);
}

String getShortTimestamp() {
  unsigned long totalSeconds = millis() / 1000;
  char buffer[7];
  snprintf(buffer, sizeof(buffer), "%02lu%02lu%02lu", 
           (totalSeconds / 3600) % 24, 
           (totalSeconds % 3600) / 60, 
           totalSeconds % 60);
  return String(buffer);
}

void sendDataViaLoRaRaw(String data) {
  currentState = STATE_LORA_SENDING;
  lastStateChange = millis();
  
  Serial.println("🚀 通过LoRaWAN发送原始数据...");
  
  // 将数据转换为十六进制格式
  String hexData = stringToHex(data);
  
  // 发送AT命令
  String command = "AT+MSGHEX=" + hexData;
  sendATCommand(command);
}

String stringToHex(String input) {
  String hexString = "";
  for (int i = 0; i < input.length(); i++) {
    char c = input.charAt(i);
    if (c < 16) hexString += "0";
    hexString += String(c, HEX);
  }
  return hexString;
}

void checkModuleStatus() {
  Serial.println("🔍 检查LoRa模块状态...");
  
  // 检查模块版本
  sendATCommand("AT+VER");
  
  // 检查设备信息
  sendATCommand("AT+ID");
  
  // 检查当前模式
  sendATCommand("AT+MODE?");
  
  // 检查数据速率
  sendATCommand("AT+DR?");
  
  Serial.println("✅ 状态检查完成");
}

// ==================== WiFi扫描功能 ====================

void setLocationAndScan() {
  Serial.println("\n📍 请输入当前位置描述:");
  Serial.println("   (例如: 'ES203教室', 'Rue Jussieu', '二楼图书馆'等)");
  Serial.print(">> ");
  
  while (!Serial.available()) {
    delay(100);
  }
  
  currentLocation = Serial.readStringUntil('\n');
  currentLocation.trim();
  
  if (currentLocation.length() == 0) {
    Serial.println("❌ 位置描述不能为空");
    return;
  }
  
  Serial.println("✅ 位置设置为: " + currentLocation);
  Serial.println("🔍 开始扫描...");
  
  performWiFiScan();
}

bool shouldFilterNetwork(String ssid) {
  if (ssid.length() == 0) {
    return true;
  }
  
  String ssidLower = ssid;
  ssidLower.toLowerCase();
  
  for (int i = 0; i < FILTERED_COUNT; i++) {
    String keyword = FILTERED_KEYWORDS[i];
    keyword.toLowerCase();
    
    if (ssidLower.indexOf(keyword) >= 0) {
      return true;
    }
  }
  
  return false;
}

void performWiFiScan() {
  currentState = STATE_WIFI_SCANNING;
  lastStateChange = millis();
  
  Serial.println("\n📡 正在扫描位置: " + currentLocation);
  Serial.println("⏳ 请稍候...");
  
  int networkCount = WiFi.scanNetworks(false, true);
  
  if (networkCount == 0) {
    Serial.println("❌ 未检测到WiFi网络");
    currentState = STATE_IDLE;
    return;
  }
  
  Serial.println("✅ 检测到 " + String(networkCount) + " 个网络");
  Serial.println("🔄 正在过滤无关网络...");
  
  scanCount++;
  saveScanCount(scanCount);
  
  int savedCount = 0;
  int filteredCount = 0;
  
  Serial.println("\n📋 扫描结果:");
  Serial.println("-----------");
  
  for (int i = 0; i < networkCount; i++) {
    String ssid = WiFi.SSID(i);
    String mac = WiFi.BSSIDstr(i);
    int rssi = WiFi.RSSI(i);
    int channel = WiFi.channel(i);
    
    if (shouldFilterNetwork(ssid)) {
      filteredCount++;
      Serial.print("❌ 已过滤: ");
      Serial.print(ssid.length() > 0 ? ssid : "[隐藏网络]");
      Serial.print(" (");
      Serial.print(mac);
      Serial.println(")");
      continue;
    }
    
    if (rssi > -85) {
      saveNetworkToCSV(scanCount, currentLocation, ssid, mac, rssi, channel);
      savedCount++;
      
      Serial.print("✅ ");
      Serial.print(savedCount);
      Serial.print(". ");
      Serial.print(ssid);
      Serial.print(" (");
      Serial.print(mac);
      Serial.print(") - 信号:");
      Serial.print(rssi);
      Serial.print(" dBm - 信道:");
      Serial.println(channel);
    } else {
      filteredCount++;
      Serial.print("📶 信号弱已跳过: ");
      Serial.print(ssid);
      Serial.print(" (");
      Serial.print(rssi);
      Serial.println(" dBm)");
    }
  }
  
  Serial.println("\n📊 扫描统计:");
  Serial.println("   已保存网络: " + String(savedCount) + " 个");
  Serial.println("   已过滤网络: " + String(filteredCount) + " 个");
  Serial.println("   总扫描次数: " + String(scanCount));
  
  currentState = STATE_IDLE;
  Serial.println("\n💡 输入 't' 发送数据到LoRaWAN，'s' 新扫描，'m' 显示菜单\n");
}

// ==================== 数据管理功能 ====================

void listStoredData() {
  Serial.println("\n📊 存储的WiFi数据:");
  Serial.println("==================");
  
  if(!SPIFFS.exists(CSV_FILE_PATH)){
    Serial.println("❌ 没有存储的数据");
    return;
  }
  
  File file = SPIFFS.open(CSV_FILE_PATH, "r");
  if(!file){
    Serial.println("❌ 无法打开数据文件");
    return;
  }
  
  // 读取表头
  String header = file.readStringUntil('\n');
  Serial.println("表头: " + header);
  Serial.println("----------------------------");
  
  int lineCount = 0;
  while(file.available()){
    String line = file.readStringUntil('\n');
    if(line.length() > 0){
      lineCount++;
      
      // 解析CSV行
      int commas[6];
      int commaCount = 0;
      for(int i = 0; i < line.length() && commaCount < 6; i++){
        if(line.charAt(i) == ','){
          commas[commaCount++] = i;
        }
      }
      
      if(commaCount >= 5){
        String scanID = line.substring(0, commas[0]);
        String location = line.substring(commas[0] + 1, commas[1]);
        String ssid = line.substring(commas[1] + 1, commas[2]);
        String mac = line.substring(commas[2] + 1, commas[3]);
        String rssi = line.substring(commas[3] + 1, commas[4]);
        String channel = line.substring(commas[4] + 1, commas[5]);
        String timestamp = line.substring(commas[5] + 1);
        
        Serial.print("  📍 ");
        Serial.print(location);
        Serial.print(" | ");
        Serial.print(ssid);
        Serial.print(" (");
        Serial.print(mac);
        Serial.print(") | 信号:");
        Serial.print(rssi);
        Serial.print(" dBm | 信道:");
        Serial.print(channel);
        Serial.print(" | 时间:");
        Serial.println(timestamp);
      }
    }
  }
  file.close();
  
  Serial.println("\n📈 总计: " + String(lineCount) + " 个网络记录");
}

void deleteLocationData() {
  Serial.println("\n🗑️ 删除特定位置数据");
  Serial.println("===================");
  
  if(!SPIFFS.exists(CSV_FILE_PATH)){
    Serial.println("❌ 数据库为空，无数据可删除");
    return;
  }
  
  // 先显示所有位置供用户参考
  Serial.println("当前数据库中的位置:");
  Serial.println("-------------------");
  
  String locations[100];
  int locationCount = getAllLocations(locations, 100);
  
  if(locationCount == 0){
    Serial.println("❌ 未找到任何位置数据");
    return;
  }
  
  Serial.println("\n📍 请输入要删除的位置名称:");
  Serial.println("   (输入完整位置名称，如: 'ES203教室')");
  Serial.print(">> ");
  
  // 等待用户输入
  while(!Serial.available()){
    delay(100);
  }
  
  String targetLocation = Serial.readStringUntil('\n');
  targetLocation.trim();
  
  if(targetLocation.length() == 0){
    Serial.println("❌ 位置名称不能为空");
    return;
  }
  
  // 确认删除
  Serial.println("\n⚠️  确认要删除位置 '" + targetLocation + "' 的所有数据吗？");
  Serial.println("   此操作不可撤销！");
  Serial.println("   输入 'YES' 确认删除，其他输入取消:");
  Serial.print(">> ");
  
  while(!Serial.available()){
    delay(100);
  }
  
  String confirmation = Serial.readStringUntil('\n');
  confirmation.trim();
  
  if(confirmation != "YES"){
    Serial.println("❌ 删除操作已取消");
    return;
  }
  
  // 执行删除 - 创建临时文件，复制除了目标位置之外的所有行
  File tempFile = SPIFFS.open("/temp.csv", "w");
  File originalFile = SPIFFS.open(CSV_FILE_PATH, "r");
  
  if(!tempFile || !originalFile){
    Serial.println("❌ 文件操作失败");
    if(tempFile) tempFile.close();
    if(originalFile) originalFile.close();
    return;
  }
  
  // 复制表头
  String header = originalFile.readStringUntil('\n');
  tempFile.println(header);
  
  int deletedCount = 0;
  while(originalFile.available()){
    String line = originalFile.readStringUntil('\n');
    if(line.length() > 0){
      int firstComma = line.indexOf(',');
      int secondComma = line.indexOf(',', firstComma + 1);
      String location = line.substring(firstComma + 1, secondComma);
      
      if(location != targetLocation){
        tempFile.println(line);
      } else {
        deletedCount++;
      }
    }
  }
  
  originalFile.close();
  tempFile.close();
  
  // 用临时文件替换原文件
  SPIFFS.remove(CSV_FILE_PATH);
  SPIFFS.rename("/temp.csv", CSV_FILE_PATH);
  
  Serial.println("✅ 已删除位置 '" + targetLocation + "' 的 " + String(deletedCount) + " 条记录");
  
  // 更新统计信息
  showDatabaseStats();
}

void clearAllData() {
  Serial.println("\n🗑️ 清空整个数据库");
  Serial.println("================");
  
  if(!SPIFFS.exists(CSV_FILE_PATH)){
    Serial.println("❌ 数据库已为空");
    return;
  }
  
  // 显示当前数据统计
  int totalNetworks = countTotalNetworks();
  Serial.println("当前数据库统计:");
  Serial.println("   扫描次数: " + String(scanCount));
  Serial.println("   网络记录: " + String(totalNetworks));
  Serial.println("   位置数量: " + String(countUniqueLocations()));
  
  // 确认删除
  Serial.println("\n⚠️  ⚠️  ⚠️  警告 ⚠️  ⚠️  ⚠️");
  Serial.println("   此操作将删除所有数据，不可恢复！");
  Serial.println("   输入 'DELETE_ALL' 确认清空数据库:");
  Serial.print(">> ");
  
  while(!Serial.available()){
    delay(100);
  }
  
  String confirmation = Serial.readStringUntil('\n');
  confirmation.trim();
  
  if(confirmation != "DELETE_ALL"){
    Serial.println("❌ 清空操作已取消");
    return;
  }
  
  // 执行清空
  SPIFFS.remove(CSV_FILE_PATH);
  SPIFFS.remove(SCAN_COUNT_FILE);
  scanCount = 0;
  
  Serial.println("✅ 数据库已完全清空");
  Serial.println("💾 所有数据已被永久删除");
}

void showDatabaseInfo() {
  Serial.println("\n📊 数据库详细信息");
  Serial.println("==================");
  
  int totalNetworks = countTotalNetworks();
  int uniqueLocations = countUniqueLocations();
  
  Serial.println("📈 基本统计:");
  Serial.println("   总扫描次数: " + String(scanCount));
  Serial.println("   总网络记录: " + String(totalNetworks));
  Serial.println("   唯一位置数: " + String(uniqueLocations));
  
  if(totalNetworks > 0){
    Serial.println("\n📍 所有位置列表:");
    Serial.println("----------------");
    
    String locations[100];
    int locationCount = getAllLocations(locations, 100);
    
    // 显示位置统计
    for(int i = 0; i < locationCount; i++){
      APData apList[20];
      int apCount = readAPsFromCSV(apList, 20, 0, locations[i]);
      Serial.print("  ");
      Serial.print(i + 1);
      Serial.print(". ");
      Serial.print(locations[i]);
      Serial.print(" - ");
      Serial.print(apCount);
      Serial.println(" 条记录");
    }
    
    Serial.println("\n💡 使用 'd' 命令删除特定位置数据");
    Serial.println("💡 使用 'c' 命令清空整个数据库");
  }
}

void showFilterSettings() {
  Serial.println("\n⚙️ 当前过滤设置:");
  Serial.println("=================");
  Serial.println("以下关键词的WiFi网络将被过滤:");
  
  for(int i = 0; i < FILTERED_COUNT; i++){
    Serial.print("  ");
    Serial.print(i + 1);
    Serial.print(". ");
    Serial.println(FILTERED_KEYWORDS[i]);
  }
  
  Serial.println("\n💡 这些包括:");
  Serial.println("   - 教育网络: eduroam");
  Serial.println("   - 手机热点: iPhone, Xiaomi, Galaxy, HUAWEI等");
  Serial.println("   - 移动热点: Hotspot, MIFI, AndroidAP等");
  Serial.println("   - 隐藏网络也会被过滤");
  
  if(scanCount > 0){
    Serial.println("\n📊 当前已保存 " + String(scanCount) + " 次扫描数据");
  }
}

// ==================== 辅助函数 ====================

String getTimestamp() {
  static unsigned long startTime = millis();
  unsigned long elapsed = (millis() - startTime) / 1000;
  
  int hours = (elapsed / 3600) % 24;
  int minutes = (elapsed % 3600) / 60;
  int seconds = elapsed % 60;
  
  char buffer[20];
  snprintf(buffer, sizeof(buffer), "2025-01-20T%02d:%02d:%02d", hours, minutes, seconds);
  return String(buffer);
}

// ==================== 实时测量模式 ====================

// ==================== 实时测量模式 ====================

void startRealtimeMode() {
  Serial.println("\n🚀 启动实时测量模式");
  
  // 检查LoRa连接状态
  if (!isLoRaJoined) {
    Serial.println("⚠️  LoRaWAN未连接，实时数据可能无法发送");
    Serial.println("💡 是否继续？(y/n)");
    Serial.print(">> ");
    
    unsigned long startTime = millis();
    while (!Serial.available() && millis() - startTime < 5000) {
      delay(100);
    }
    
    if (Serial.available()) {
      String choice = Serial.readStringUntil('\n');
      choice.trim();
      if (choice != "y" && choice != "Y") {
        Serial.println("❌ 用户取消");
        return;
      }
    }
  }
  
  isRealtimeMode = true;
  currentState = STATE_REALTIME_SCANNING;
  lastRealtimeScan = millis(); // 设置当前时间为上次扫描时间
  
  Serial.println("✅ 实时测量模式已启动");
  Serial.println("📊 配置:");
  Serial.println("   扫描间隔: " + String(realtimeInterval / 1000) + "秒");
  Serial.println("   发送AP数量: " + String(realtimeAPCount));
  Serial.println("   定位算法: " + realtimeMethod);
  Serial.println("   LoRa状态: " + String(isLoRaJoined ? "已连接" : "未连接"));
  Serial.println("\n💡 实时数据将直接发送到云端，不存储到本地数据库");
  Serial.println("💡 输入 'stop' 停止实时测量模式");
  Serial.println("🔄 开始循环扫描...");
}

void stopRealtimeMode() {
  if (!isRealtimeMode) {
    Serial.println("❌ 实时测量模式未运行");
    return;
  }
  
  isRealtimeMode = false;
  currentState = STATE_IDLE;
  
  Serial.println("🛑 实时测量模式已停止");
  printMainMenu();
}

void configureRealtimeMode() {
  Serial.println("\n⚙️ 配置实时测量模式");
  Serial.println("==================");
  
  Serial.println("当前配置:");
  Serial.println("  1. 扫描间隔: " + String(realtimeInterval / 1000) + "秒");
  Serial.println("  2. 发送AP数量: " + String(realtimeAPCount));
  Serial.println("  3. 定位算法: " + realtimeMethod);
  Serial.println("\n选择要修改的配置 (1-3) 或输入 'c' 取消:");
  Serial.print(">> ");
  
  unsigned long startTime = millis();
  while (!Serial.available() && millis() - startTime < 10000) {
    delay(100);
  }
  
  if (!Serial.available()) {
    Serial.println("❌ 输入超时");
    return;
  }
  
  String choice = Serial.readStringUntil('\n');
  choice.trim();
  
  if (choice == "c") {
    Serial.println("❌ 取消配置");
    return;
  }
  
  if (choice == "1") {
    Serial.println("📅 设置扫描间隔（秒，10-300）:");
    Serial.print(">> ");
    
    while (!Serial.available()) {
      delay(100);
    }
    
    String intervalStr = Serial.readStringUntil('\n');
    intervalStr.trim();
    int intervalSec = intervalStr.toInt();
    
    if (intervalSec >= 10 && intervalSec <= 300) {
      realtimeInterval = intervalSec * 1000;
      Serial.println("✅ 扫描间隔设置为: " + String(intervalSec) + "秒");
    } else {
      Serial.println("❌ 无效的间隔时间，保持在: " + String(realtimeInterval / 1000) + "秒");
    }
    
  } else if (choice == "2") {
    Serial.println("📶 设置每次发送的AP数量（1-5）:");
    Serial.print(">> ");
    
    while (!Serial.available()) {
      delay(100);
    }
    
    String countStr = Serial.readStringUntil('\n');
    countStr.trim();
    int count = countStr.toInt();
    
    if (count >= 1 && count <= 5) {
      realtimeAPCount = count;
      Serial.println("✅ 发送AP数量设置为: " + String(count));
    } else {
      Serial.println("❌ 无效的数量，保持在: " + String(realtimeAPCount));
    }
    
  } else if (choice == "3") {
    Serial.println("🧮 选择定位算法:");
    Serial.println("  1. 三边测量算法（精度较高）");
    Serial.println("  2. 加权质心算法（速度较快）");
    Serial.print(">> ");
    
    while (!Serial.available()) {
      delay(100);
    }
    
    String methodChoice = Serial.readStringUntil('\n');
    methodChoice.trim();
    
    if (methodChoice == "1") {
      realtimeMethod = "trilateration";
      Serial.println("✅ 定位算法设置为: 三边测量算法");
    } else if (methodChoice == "2") {
      realtimeMethod = "weighted";
      Serial.println("✅ 定位算法设置为: 加权质心算法");
    } else {
      Serial.println("❌ 无效选择，保持在: " + realtimeMethod);
    }
    
  } else {
    Serial.println("❌ 无效选择");
  }
}

void performRealtimeScan() {
  if (!isRealtimeMode || currentState != STATE_REALTIME_SCANNING) {
    return;
  }
  
  unsigned long currentTime = millis();
  
  // 检查是否达到扫描间隔
  if (currentTime - lastRealtimeScan >= realtimeInterval) {
    // 立即更新时间戳，避免重复触发
    lastRealtimeScan = currentTime;
    
    Serial.println("\n========================================");
    Serial.println("🔍 实时扫描 #" + String(scanCount + 1));
    Serial.println("🕐 时间: " + getShortTimestamp());
    
    // 执行WiFi扫描
    int networkCount = WiFi.scanNetworks(false, true);
    
    if (networkCount == 0) {
      Serial.println("❌ 未检测到WiFi网络");
      return;
    }
    
    Serial.println("✅ 检测到 " + String(networkCount) + " 个网络");
    
    // 收集所有AP数据
    APData apList[20];
    int validCount = 0;
    
    for (int i = 0; i < networkCount && validCount < 20; i++) {
      String ssid = WiFi.SSID(i);
      String mac = WiFi.BSSIDstr(i);
      int rssi = WiFi.RSSI(i);
      int channel = WiFi.channel(i);
      
      if (shouldFilterNetwork(ssid)) {
        continue;
      }
      
      // 只收集信号强度大于-85的
      if (rssi > -85) {
        apList[validCount].mac = mac;
        apList[validCount].rssi = rssi;
        apList[validCount].ssid = ssid;
        apList[validCount].channel = channel;
        validCount++;
      }
    }
    
    if (validCount > 0) {
      // 按RSSI从强到弱排序
      for (int i = 0; i < validCount - 1; i++) {
        for (int j = i + 1; j < validCount; j++) {
          if (apList[i].rssi < apList[j].rssi) {
            APData temp = apList[i];
            apList[i] = apList[j];
            apList[j] = temp;
          }
        }
      }
      
      // 显示检测到的AP
      int displayCount = min(validCount, 3);
      Serial.println("📶 最强的 " + String(displayCount) + " 个AP:");
      for (int i = 0; i < displayCount; i++) {
        Serial.print("   ");
        Serial.print(i + 1);
        Serial.print(". ");
        Serial.print(apList[i].ssid);
        Serial.print(" (");
        Serial.print(apList[i].mac);
        Serial.print(") RSSI:");
        Serial.println(apList[i].rssi);
      }
      
      // 构建实时数据
      String realtimeData = buildRealtimeAPData(apList, min(validCount, realtimeAPCount));
      
      if (realtimeData.length() > 0) {
        Serial.println("📤 发送实时数据...");
        Serial.println("📦 数据: " + realtimeData);
        Serial.println("📏 长度: " + String(realtimeData.length()) + " 字符");
        
        // 发送数据到LoRaWAN
        if (isLoRaJoined) {
          sendRealtimeDataViaLoRa(realtimeData);
        } else {
          Serial.println("⚠️  LoRaWAN未连接，跳过发送");
          // 即使无法发送，也继续循环
          Serial.println("🔄 继续下一次扫描...");
        }
      }
      
      scanCount++;
    } else {
      Serial.println("❌ 没有符合条件的AP");
    }
    
    // 显示下次扫描时间
    unsigned long nextScan = lastRealtimeScan + realtimeInterval;
    unsigned long remainingTime = (nextScan - millis()) / 1000;
    Serial.println("⏰ 下次扫描: " + String(remainingTime) + "秒后");
    Serial.println("========================================");
  }
}

String buildRealtimeAPData(APData apList[], int count) {
  // 确保格式严格：RT|MAC1,RSSI1;MAC2,RSSI2|HHMMSS|T
  // 没有空格，MAC地址确保12位
  
  String data = "RT|";
  
  for (int i = 0; i < count; i++) {
    String cleanMAC = apList[i].mac;
    
    // 确保MAC地址格式正确：移除所有冒号和空格
    cleanMAC.replace(":", "");
    cleanMAC.replace(" ", "");
    cleanMAC.trim();
    
    // 检查MAC地址长度
    if (cleanMAC.length() != 12) {
      Serial.println("⚠️  MAC地址长度错误: " + cleanMAC + " (长度=" + String(cleanMAC.length()) + ")");
      continue; // 跳过这个AP
    }
    
    // 确保RSSI是整数
    int rssi = apList[i].rssi;
    
    data += cleanMAC + "," + String(rssi);
    if (i < count - 1) data += ";";
  }
  
  // 如果没有任何有效AP，返回空字符串
  if (data == "RT|") {
    return "";
  }
  
  data += "|" + getShortTimestamp();
  data += "|T"; // T表示三边测量算法
  
  // 检查数据长度
  Serial.println("📏 数据长度: " + String(data.length()) + " 字符");
  Serial.println("📦 数据内容: " + data);
  
  return data;
}

// 修改 sendRealtimeDataViaLoRa 函数，使其在发送完成后返回实时扫描状态
void sendRealtimeDataViaLoRa(String data) {
  if (!isRealtimeMode) {
    Serial.println("🛑 实时模式已停止，取消发送");
    return;
  }
  
  if (data.length() == 0) {
    Serial.println("❌ 没有有效数据可发送");
    return;
  }
  
  // 确保数据长度
  if (data.length() > 50) {
    // 简化数据
    int lastPipe = data.lastIndexOf('|');
    if (lastPipe > 3) {
      data = data.substring(0, lastPipe);
    }
    
    if (data.length() > 50) {
      // 只保留第一个AP
      int firstSemicolon = data.indexOf(';');
      if (firstSemicolon != -1) {
        data = data.substring(0, firstSemicolon);
      }
    }
  }
  
  // 进入发送状态
  currentState = STATE_LORA_SENDING;
  lastStateChange = millis();
  
  Serial.println("🚀 发送数据到LoRaWAN...");
  
  // 将数据转换为十六进制格式
  String hexData = stringToHex(data);
  
  // 发送AT命令
  String command = "AT+MSGHEX=" + hexData;
  Serial.println("➡️  发送: " + command);
  loraSerial.println(command);
  
  // 注意：发送完成后，checkLoRaResponse()会处理响应并将状态改回STATE_REALTIME_SCANNING
}

// 辅助函数：取最小值
int min(int a, int b) {
  return (a < b) ? a : b;
}
String ensureMaxLength(String data, int maxLength) {
  if (data.length() <= maxLength) {
    return data;
  }
  
  // 如果数据过长，逐步简化
  Serial.println("⚠️  数据过长 (" + String(data.length()) + " > " + String(maxLength) + ")，进行压缩");
  
  // 1. 移除时间戳
  int lastPipe = data.lastIndexOf('|');
  if (lastPipe != -1) {
    data = data.substring(0, lastPipe);
    Serial.println("📦 移除时间戳后: " + data);
  }
  
  if (data.length() <= maxLength) {
    return data;
  }
  
  // 2. 减少AP数量
  int firstSemicolon = data.indexOf(';');
  if (firstSemicolon != -1) {
    int secondSemicolon = data.indexOf(';', firstSemicolon + 1);
    if (secondSemicolon != -1) {
      // 只保留前2个AP
      data = data.substring(0, secondSemicolon);
      Serial.println("📦 减少AP数量后: " + data);
    }
  }
  
  // 3. 如果仍然过长，使用更短的MAC（移除校验部分）
  if (data.length() > maxLength) {
    // 简化MAC地址（使用后6位）
    int commaPos = data.indexOf(',');
    if (commaPos != -1) {
      String prefix = data.substring(0, data.indexOf('|') + 1);
      String macPart = data.substring(data.indexOf('|') + 1, commaPos);
      String rest = data.substring(commaPos);
      
      if (macPart.length() > 6) {
        macPart = macPart.substring(macPart.length() - 6);
        data = prefix + macPart + rest;
        Serial.println("📦 简化MAC后: " + data);
      }
    }
  }
  
  return data;
}