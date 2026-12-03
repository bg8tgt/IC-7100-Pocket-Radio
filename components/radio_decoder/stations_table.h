// ===========================================================================
// AI-Passport 电台表 —— 直接内置自 bg8tgt-clock-gps 工程（radio-esp32-kit 130 台）
//
// 来源：sketch/src/radio_manager.h  kDefaultStations[]（2026-11 实测可用清单）
// 全部为蜻蜓 FM lhttp 直连 MP3（64kbps）+ RadioParadise，与原固件解码链路一致。
//
// 排列顺序（保持源表顺序）：
//   tier 0  中央/中国（国家级）
//   tier 1  云南（省级 + 昆明）
//   tier 2  其他省 / 直辖市 / 自治区台
//   tier 3  地方城市频道
//   tier 4  网络 / 国际音乐台
//
// 用法：不按地区筛选，遍历 STATIONS[] 即得到全部电台；tier 只用于 UI 分组标签。
// ===========================================================================
#pragma once
#include <stdint.h>
#include <stddef.h>

struct RadioStation {
  const char *name;      // UTF-8 台名
  const char *url;
  uint8_t     tier;      // 0=中央 1=云南 2=省台 3=地方 4=网络，越小越靠前
  const char *group;     // UI 分组标签
};
typedef struct RadioStation RadioStation;  // C 文件需要 typedef（C++ 可省略 struct）

static const RadioStation STATIONS[] = {
  // ---- 中央 / 中国 ----
  { "中国之声", "http://lhttp.qingting.fm/live/15318317/64k.mp3", 0, "中央" },
  { "国际新闻广播", "http://lhttp.qingting.fm/live/20500172/64k.mp3", 0, "中央" },
  // ---- 云南（省级 + 昆明） ----
  { "云南新闻广播 FM105.8", "http://lhttp.qingting.fm/live/1926/64k.mp3", 1, "云南" },
  { "云南经济广播 FM88.7", "http://lhttp.qingting.fm/live/1927/64k.mp3", 1, "云南" },
  { "云南交通广播 FM91.8", "http://lhttp.qingting.fm/live/1928/64k.mp3", 1, "云南" },
  { "云南音乐广播 FM97", "http://lhttp.qingting.fm/live/1929/64k.mp3", 1, "云南" },
  { "云南民族广播 SW7210", "http://lhttp.qingting.fm/live/1933/64k.mp3", 1, "云南" },
  { "昆明阳光广播", "http://lhttp.qingting.fm/live/1934/64k.mp3", 1, "云南" },
  { "昆明汽车广播 FM95.4", "http://lhttp.qingting.fm/live/1936/64k.mp3", 1, "云南" },
  { "昆明资讯频率", "http://lhttp.qingting.fm/live/1937/64k.mp3", 1, "云南" },
  // ---- 其他省 / 直辖市 / 自治区台 ----
  { "上海经典947", "http://lhttp.qingting.fm/live/267/64k.mp3", 2, "省台" },
  { "上海新闻广播", "http://lhttp.qingting.fm/live/270/64k.mp3", 2, "省台" },
  { "上海动感101", "http://lhttp.qingting.fm/live/274/64k.mp3", 2, "省台" },
  { "北京音乐广播 FM97.4", "http://lhttp.qingting.fm/live/332/64k.mp3", 2, "省台" },
  { "北京文艺广播 FM87.6", "http://lhttp.qingting.fm/live/333/64k.mp3", 2, "省台" },
  { "北京交通广播 FM103.9", "http://lhttp.qingting.fm/live/336/64k.mp3", 2, "省台" },
  { "北京新闻广播 FM100.6", "http://lhttp.qingting.fm/live/339/64k.mp3", 2, "省台" },
  { "广东南方生活广播 FM93.6", "http://lhttp.qingting.fm/live/468/64k.mp3", 2, "省台" },
  { "广东城市之声爱车 FM103.6", "http://lhttp.qingting.fm/live/469/64k.mp3", 2, "省台" },
  { "广东优悦广播 FM105.7", "http://lhttp.qingting.fm/live/470/64k.mp3", 2, "省台" },
  { "广东文体广播 FM107.7", "http://lhttp.qingting.fm/live/471/64k.mp3", 2, "省台" },
  { "重庆音乐广播 FM88.1", "http://lhttp.qingting.fm/live/647/64k.mp3", 2, "省台" },
  { "四川民族广播 AM954", "http://lhttp.qingting.fm/live/1115/64k.mp3", 2, "省台" },
  { "广东新闻频道 FM91.4", "http://lhttp.qingting.fm/live/1254/64k.mp3", 2, "省台" },
  { "广东珠江经济台 FM97.4", "http://lhttp.qingting.fm/live/1259/64k.mp3", 2, "省台" },
  { "广东音乐之声 FM99.3", "http://lhttp.qingting.fm/live/1260/64k.mp3", 2, "省台" },
  { "广东羊城交通广播 FM105.2", "http://lhttp.qingting.fm/live/1262/64k.mp3", 2, "省台" },
  { "楚天交通广播 FM92.7", "http://lhttp.qingting.fm/live/1291/64k.mp3", 2, "省台" },
  { "重庆新闻广播 FM96.8", "http://lhttp.qingting.fm/live/1498/64k.mp3", 2, "省台" },
  { "重庆交通广播 FM95.5", "http://lhttp.qingting.fm/live/1500/64k.mp3", 2, "省台" },
  { "重庆都市广播 FM93.8", "http://lhttp.qingting.fm/live/1502/64k.mp3", 2, "省台" },
  { "陕西交通广播 FM91.6", "http://lhttp.qingting.fm/live/1601/64k.mp3", 2, "省台" },
  { "陕西农村广播 AM900", "http://lhttp.qingting.fm/live/1602/64k.mp3", 2, "省台" },
  { "河北新闻广播 FM104.3", "http://lhttp.qingting.fm/live/1644/64k.mp3", 2, "省台" },
  { "河北故事广播 FM107.9", "http://lhttp.qingting.fm/live/1645/64k.mp3", 2, "省台" },
  { "河北交通广播 FM99.2", "http://lhttp.qingting.fm/live/1646/64k.mp3", 2, "省台" },
  { "河北音乐广播 FM102.4", "http://lhttp.qingting.fm/live/1649/64k.mp3", 2, "省台" },
  { "河北农民广播 AM558", "http://lhttp.qingting.fm/live/1650/64k.mp3", 2, "省台" },
  { "河北旅游广播 AM603", "http://lhttp.qingting.fm/live/1651/64k.mp3", 2, "省台" },
  { "山东音乐广播 FM99.1", "http://lhttp.qingting.fm/live/1665/64k.mp3", 2, "省台" },
  { "福建新闻广播 FM103.6", "http://lhttp.qingting.fm/live/1731/64k.mp3", 2, "省台" },
  { "福建交通广播 FM100.7", "http://lhttp.qingting.fm/live/1733/64k.mp3", 2, "省台" },
  { "福建私家车广播 FM98.7", "http://lhttp.qingting.fm/live/1736/64k.mp3", 2, "省台" },
  { "广西新闻910 FM91.0", "http://lhttp.qingting.fm/live/1753/64k.mp3", 2, "省台" },
  { "广西女主播电台 FM97.0", "http://lhttp.qingting.fm/live/1754/64k.mp3", 2, "省台" },
  { "广西私家车930 FM93.0", "http://lhttp.qingting.fm/live/1756/64k.mp3", 2, "省台" },
  { "广西北部湾之声 FM96.4", "http://lhttp.qingting.fm/live/1757/64k.mp3", 2, "省台" },
  { "宁夏交通广播 FM98.4", "http://lhttp.qingting.fm/live/1840/64k.mp3", 2, "省台" },
  { "海南新闻广播 FM88.6", "http://lhttp.qingting.fm/live/1861/64k.mp3", 2, "省台" },
  { "海南国际旅游之声 FM103.8", "http://lhttp.qingting.fm/live/1862/64k.mp3", 2, "省台" },
  { "新疆新闻广播 FM96.1", "http://lhttp.qingting.fm/live/1902/64k.mp3", 2, "省台" },
  { "新疆蒙古语广播", "http://lhttp.qingting.fm/live/1903/64k.mp3", 2, "省台" },
  { "新疆私家车广播 FM92.9", "http://lhttp.qingting.fm/live/1909/64k.mp3", 2, "省台" },
  { "新疆交通广播 FM94.9", "http://lhttp.qingting.fm/live/1910/64k.mp3", 2, "省台" },
  { "安徽小说评书", "http://lhttp.qingting.fm/live/1951/64k.mp3", 2, "省台" },
  { "江苏交通广播 FM101.1", "http://lhttp.qingting.fm/live/4054/64k.mp3", 2, "省台" },
  { "浙江之声 FM88", "http://lhttp.qingting.fm/live/4518/64k.mp3", 2, "省台" },
  { "浙江财富广播 FM95", "http://lhttp.qingting.fm/live/4519/64k.mp3", 2, "省台" },
  { "浙江交通之声 FM93", "http://lhttp.qingting.fm/live/4522/64k.mp3", 2, "省台" },
  { "浙江女主播电台 FM104.5", "http://lhttp.qingting.fm/live/4524/64k.mp3", 2, "省台" },
  { "广东股市广播 FM95.3", "http://lhttp.qingting.fm/live/4847/64k.mp3", 2, "省台" },
  { "浙江动听音乐调频 FM96.8", "http://lhttp.qingting.fm/live/4866/64k.mp3", 2, "省台" },
  { "河北生活广播 FM88.8", "http://lhttp.qingting.fm/live/4867/64k.mp3", 2, "省台" },
  { "河北私家车广播 FM90.7", "http://lhttp.qingting.fm/live/4868/64k.mp3", 2, "省台" },
  { "陕西音乐广播 FM98.8", "http://lhttp.qingting.fm/live/4873/64k.mp3", 2, "省台" },
  { "广西音乐台 FM95.0", "http://lhttp.qingting.fm/live/4875/64k.mp3", 2, "省台" },
  { "海南音乐广播 FM94.5", "http://lhttp.qingting.fm/live/4878/64k.mp3", 2, "省台" },
  { "四川新闻综合广播 FM98.1", "http://lhttp.qingting.fm/live/4906/64k.mp3", 2, "省台" },
  { "海南交通广播 FM100", "http://lhttp.qingting.fm/live/4911/64k.mp3", 2, "省台" },
  { "江苏新闻广播 FM93.7", "http://lhttp.qingting.fm/live/4944/64k.mp3", 2, "省台" },
  { "龙广交通广播 FM99.8", "http://lhttp.qingting.fm/live/4973/64k.mp3", 2, "省台" },
  { "龙广新闻广播 FM94.6", "http://lhttp.qingting.fm/live/4974/64k.mp3", 2, "省台" },
  { "龙广青苹果之声 FM104.6", "http://lhttp.qingting.fm/live/4976/64k.mp3", 2, "省台" },
  { "青海交通音乐广播 FM97.2", "http://lhttp.qingting.fm/live/5009/64k.mp3", 2, "省台" },
  { "江苏新闻综合广播 AM702", "http://lhttp.qingting.fm/live/5055/64k.mp3", 2, "省台" },
  { "两广之声音乐台", "http://lhttp.qingting.fm/live/20500149/64k.mp3", 2, "省台" },
  // ---- 地方城市频道 ----
  { "东广新闻台 FM90.9", "http://lhttp.qingting.fm/live/275/64k.mp3", 3, "地方" },
  { "沈阳都市广播 FM92.1", "http://lhttp.qingting.fm/live/1099/64k.mp3", 3, "地方" },
  { "沈阳音乐广播 FM98.6", "http://lhttp.qingting.fm/live/1101/64k.mp3", 3, "地方" },
  { "宁波交通广播 FM93.9", "http://lhttp.qingting.fm/live/1140/64k.mp3", 3, "地方" },
  { "温州绿色之声 FM93.8", "http://lhttp.qingting.fm/live/1158/64k.mp3", 3, "地方" },
  { "太原音乐广播 FM102.6", "http://lhttp.qingting.fm/live/1185/64k.mp3", 3, "地方" },
  { "郑州汽车广播 FM91.2", "http://lhttp.qingting.fm/live/1211/64k.mp3", 3, "地方" },
  { "郑州新闻广播 FM98.6", "http://lhttp.qingting.fm/live/1220/64k.mp3", 3, "地方" },
  { "郑州车道931", "http://lhttp.qingting.fm/live/1221/64k.mp3", 3, "地方" },
  { "郑州私家车 FM91.8", "http://lhttp.qingting.fm/live/1222/64k.mp3", 3, "地方" },
  { "郑州经典广播 FM107.9", "http://lhttp.qingting.fm/live/1223/64k.mp3", 3, "地方" },
  { "广州花都广播 FM100.5", "http://lhttp.qingting.fm/live/1263/64k.mp3", 3, "地方" },
  { "深圳飞扬音乐971", "http://lhttp.qingting.fm/live/1271/64k.mp3", 3, "地方" },
  { "深圳快乐1062交通广播", "http://lhttp.qingting.fm/live/1272/64k.mp3", 3, "地方" },
  { "深圳私家车广播 FM94.2", "http://lhttp.qingting.fm/live/1273/64k.mp3", 3, "地方" },
  { "珠海电台先锋951", "http://lhttp.qingting.fm/live/1274/64k.mp3", 3, "地方" },
  { "珠海电台交通音乐875", "http://lhttp.qingting.fm/live/1275/64k.mp3", 3, "地方" },
  { "鹤山电台104.7", "http://lhttp.qingting.fm/live/1286/64k.mp3", 3, "地方" },
  { "武汉经典音乐广播", "http://lhttp.qingting.fm/live/1297/64k.mp3", 3, "地方" },
  { "襄阳交通广播 FM89.0", "http://lhttp.qingting.fm/live/1307/64k.mp3", 3, "地方" },
  { "襄阳交通广播 FM89.0B", "http://lhttp.qingting.fm/live/1308/64k.mp3", 3, "地方" },
  { "西安新闻广播 FM95.0", "http://lhttp.qingting.fm/live/1610/64k.mp3", 3, "地方" },
  { "西安交通广播 FM104.3", "http://lhttp.qingting.fm/live/1611/64k.mp3", 3, "地方" },
  { "西安音乐广播 FM93.1", "http://lhttp.qingting.fm/live/1612/64k.mp3", 3, "地方" },
  { "济南经济广播 FM90.9", "http://lhttp.qingting.fm/live/1668/64k.mp3", 3, "地方" },
  { "济南私家车广播 FM93.6", "http://lhttp.qingting.fm/live/1670/64k.mp3", 3, "地方" },
  { "济南音乐广播88.7", "http://lhttp.qingting.fm/live/1671/64k.mp3", 3, "地方" },
  { "济南故事广播 FM104.3", "http://lhttp.qingting.fm/live/1672/64k.mp3", 3, "地方" },
  { "青岛新闻广播 FM107.6", "http://lhttp.qingting.fm/live/1673/64k.mp3", 3, "地方" },
  { "青岛交通广播 FM89.7", "http://lhttp.qingting.fm/live/1676/64k.mp3", 3, "地方" },
  { "无锡新闻广播 FM93.7", "http://lhttp.qingting.fm/live/2777/64k.mp3", 3, "地方" },
  { "无锡交通广播 FM106.9", "http://lhttp.qingting.fm/live/2780/64k.mp3", 3, "地方" },
  { "常州交通广播 FM90", "http://lhttp.qingting.fm/live/2796/64k.mp3", 3, "地方" },
  { "湖州综合广播湖州之声", "http://lhttp.qingting.fm/live/2810/64k.mp3", 3, "地方" },
  { "湖州交通文艺广播 FM98.5", "http://lhttp.qingting.fm/live/2811/64k.mp3", 3, "地方" },
  { "湖州经济广播 FM103.5", "http://lhttp.qingting.fm/live/2812/64k.mp3", 3, "地方" },
  { "太原私家车Radio FM104.4", "http://lhttp.qingting.fm/live/4018/64k.mp3", 3, "地方" },
  { "长沙城市之声 FM101.7", "http://lhttp.qingting.fm/live/4237/64k.mp3", 3, "其他" },
  { "潮州交通音乐广播 FM91.4", "http://lhttp.qingting.fm/live/4594/64k.mp3", 3, "地方" },
  { "潮州戏曲广播 FM103.1", "http://lhttp.qingting.fm/live/4595/64k.mp3", 3, "地方" },
  { "潮州新闻综合广播 FM94.0", "http://lhttp.qingting.fm/live/4596/64k.mp3", 3, "地方" },
  { "怀集音乐之声", "http://lhttp.qingting.fm/live/4804/64k.mp3", 3, "地方" },
  { "广州新闻电台 FM96.2", "http://lhttp.qingting.fm/live/4848/64k.mp3", 3, "地方" },
  { "潍坊音乐优生活 FM90.8", "http://lhttp.qingting.fm/live/4865/64k.mp3", 3, "地方" },
  { "长沙新闻广播 FM105.0", "http://lhttp.qingting.fm/live/4877/64k.mp3", 3, "其他" },
  { "太原交通广播 FM107", "http://lhttp.qingting.fm/live/4900/64k.mp3", 3, "地方" },
  { "郑州活力944", "http://lhttp.qingting.fm/live/4921/64k.mp3", 3, "地方" },
  { "金鹰955电台", "http://lhttp.qingting.fm/live/4937/64k.mp3", 3, "其他" },
  { "广州交通电台 FM106.1", "http://lhttp.qingting.fm/live/4955/64k.mp3", 3, "地方" },
  { "青岛故事广播 FM95.2", "http://lhttp.qingting.fm/live/4956/64k.mp3", 3, "地方" },
  { "惠州新闻综合广播 FM100", "http://lhttp.qingting.fm/live/5016/64k.mp3", 3, "地方" },
  { "黔西南金州之声 FM107.9", "http://lhttp.qingting.fm/live/5045/64k.mp3", 3, "地方" },
  { "襄阳音乐广播", "http://lhttp.qingting.fm/live/5057/64k.mp3", 3, "地方" },
  // ---- 网络 / 国际音乐台 ----
  // 本机不做 TLS（无证书包，C3 上握手也吃内存），统一走 http。
  // RadioParadise 的 http 入口同样返回 audio/mpeg，改回 http 才不会必然播放失败。
  { "RadioParadise", "http://stream.radioparadise.com/mp3-128", 4, "网络" },
};

static const size_t STATION_COUNT = sizeof(STATIONS) / sizeof(STATIONS[0]);

// UI 分组标签（按优先级排列）
static const char *STATION_GROUP_LABELS[] = { "中央", "云南", "省台", "地方", "网络" };
static const size_t STATION_GROUP_COUNT = sizeof(STATION_GROUP_LABELS) / sizeof(STATION_GROUP_LABELS[0]);
