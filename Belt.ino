#include "phyphoxBle.h"
#include "HX711.h"
#include <Preferences.h>
#include <math.h>

// 右侧 DT/SCK 若又接反，改成 1 软件对调，不用拔线
#define SWAP_DT_SCK 0
#if SWAP_DT_SCK
  #define DT_PIN  18
  #define SCK_PIN 19
#else
  #define DT_PIN  19
  #define SCK_PIN 18
#endif

// ============ 新 10kg 微型拉压 · 实测标定（已取消预热）============
const long  FLAT_RAW = -9500;      // 平放参考，只打印，不参与计算
const long  K0_DEF   = -14500;     // R0_K：正式悬挂自重，仅用于减出差值
const long  KR_DEF[3] = { -227000, -927000, -1138000 };  // +0.4 / +2.6 / +3.0 kg
const float W_DEF[3]  = { 0.40f, 2.60f, 3.00f };
const int   NPTS = 3;
// ==================================================================

// 0=三点最小二乘(默认 b≈366080) 1=只用高段2.6/3.0 2=只用3.0单点
#define B_MODE 0

HX711 scale;
Preferences prefs;

long  flatRaw = FLAT_RAW;
long  k0 = 0;
long  kR[NPTS];
float wP[NPTS];
float dP[NPTS];      // 翻正后的 Δ
float bP[NPTS];      // 各点斜率
float b = 0;         // counts/kg
float signDir = 1.0f;
bool  calOK = false;

/* 中值滤波：read() 原始计数，不减 tare */
long sampleRaw(int n) {
  long acc = 0;
  for (int k = 0; k < n; k++) {
    long v[5];
    for (int i = 0; i < 5; i++) v[i] = scale.read();
    for (int i = 0; i < 4; i++)
      for (int j = i + 1; j < 5; j++)
        if (v[i] > v[j]) { long t = v[i]; v[i] = v[j]; v[j] = t; }
    acc += (v[1] + v[2] + v[3]) / 3;
  }
  return acc / n;
}

void writeNVS() {
  prefs.putLong("ck0", k0);
  prefs.putLong("kr0", kR[0]); prefs.putLong("kr1", kR[1]); prefs.putLong("kr2", kR[2]);
  prefs.putFloat("w0", wP[0]); prefs.putFloat("w1", wP[1]); prefs.putFloat("w2", wP[2]);
}

void loadCal() {
  long v0 = prefs.getLong("ck0", 0);
  long r0 = prefs.getLong("kr0", 0), r1 = prefs.getLong("kr1", 0), r2 = prefs.getLong("kr2", 0);
  float a0 = prefs.getFloat("w0", -1), a1 = prefs.getFloat("w1", -1), a2 = prefs.getFloat("w2", -1);

  bool has = (v0 != 0) && (r0 != 0) && (r1 != 0) && (r2 != 0) &&
             (a0 > 0) && (a1 > 0) && (a2 > 0);
  if (!has) {
    k0 = K0_DEF;
    for (int i = 0; i < NPTS; i++) { kR[i] = KR_DEF[i]; wP[i] = W_DEF[i]; }
    writeNVS();
  } else {
    k0 = v0;
    kR[0]=r0; kR[1]=r1; kR[2]=r2;
    wP[0]=a0; wP[1]=a1; wP[2]=a2;
  }

  // 用最高点定方向；本传感器挂重变负 → signDir = -1
  float rawHi = (float)(kR[NPTS-1] - k0);
  signDir = (rawHi >= 0) ? 1.0f : -1.0f;

  calOK = true;
  for (int i = 0; i < NPTS; i++) {
    dP[i] = signDir * (float)(kR[i] - k0);   // ← R0_K 只在这里出场，减完退场
    if (dP[i] <= 0 || wP[i] <= 0) calOK = false;
    bP[i] = (wP[i] > 0) ? dP[i] / wP[i] : 0;
  }
  if (!calOK) { b = 0; return; }

  int start = (B_MODE == 1) ? 1 : (B_MODE == 2) ? 2 : 0;
  float swd = 0, sw2 = 0;
  for (int i = start; i < NPTS; i++) {
    swd += wP[i] * dP[i];
    sw2 += wP[i] * wP[i];
  }
  b = swd / sw2;
  if (b <= 0) { calOK = false; b = 0; }
}

void printCal() {
  Serial.println();
  Serial.println("========== ESP32 标定状态（新 10kg 件）==========");
  Serial.print("  平放参考（不参与计算） = "); Serial.println(flatRaw);
  if (!calOK) {
    Serial.println("  ⚠️ K 值无效，ch2 发 0，小程序回退 counts");
    Serial.println("================================================");
    return;
  }
  Serial.print("  R0_K(自重) = "); Serial.println(k0);
  for (int i = 0; i < NPTS; i++) {
    Serial.print("  "); Serial.print(wP[i], 2); Serial.print(" kg  R=");
    Serial.print(kR[i]); Serial.print("  Δ="); Serial.print(dP[i], 0);
    Serial.print("  b_i="); Serial.print(bP[i], 2);
    Serial.print("  校验="); Serial.print(dP[i] / b, 3); Serial.println(" kg");
  }
  Serial.print("  采用 b = "); Serial.print(b, 2);
  Serial.print(" counts/kg   B_MODE="); Serial.println(B_MODE);
  Serial.print("  方向 signDir = "); Serial.println(signDir, 0);
  Serial.print("  高段 2.6/3.0 斜率相对差 = ");
  Serial.print(fabsf(bP[2] - bP[1]) / bP[2] * 100.0f, 2); Serial.println(" %");
  Serial.println("  发往手机：ch1 = 翻正后的 R（挂重越大越大），ch2 = b");
  Serial.println("  手机端：点开始冻结本次 R0 → kg = (R - R0) / b  ← 正数");
  Serial.println("  ※ -14500 不发给手机、不进实时公式");
  Serial.println("================================================");
}

void setup() {
  Serial.begin(115200);
  delay(500);

  scale.begin(DT_PIN, SCK_PIN);
  prefs.begin("ksst_cal_v4", false);   // 隔离旧 84881.98 / v3 占位
  loadCal();

  Serial.println();
  Serial.println("===== KSST · 10kg 微型拉压 · 换算 kg 正式版（无预热）=====");
  Serial.print  ("  DT=GPIO"); Serial.print(DT_PIN);
  Serial.print  ("  SCK=GPIO"); Serial.println(SCK_PIN);
  Serial.println("接线：红 E+ / 黑+黄 E- / 绿 A- / 白 A+（测拉力绿白已对调）");
  Serial.println("※ 已取消 5 分钟预热：上电即出数，不用等");
  Serial.println("串口 115200，命令 + 回车：");
  Serial.println("  show     = 查看 K / Δ / b / 校验");
  Serial.println("  setkw <R0_K> <R0.4> <R2.6> <R3.0> 0.4 2.6 3.0  = 重标");
  Serial.println("  erase    = 清空 NVS，重启写回上面默认值");
  Serial.println("  ※ 10kg 满量程，绝不能挂 10.85kg");
  printCal();

  PhyphoxBLE::start("KSST_Belt");
  Serial.println("✅ BLE 广播中 · 上电即出数");
}

void loop() {
  if (Serial.available()) {
    String cmd = Serial.readStringUntil('\n');
    cmd.trim(); cmd.toLowerCase();

    if (cmd.startsWith("setkw")) {
      long v0, r0, r1, r2; float a0, a1, a2;
      if (sscanf(cmd.c_str(), "setkw %ld %ld %ld %ld %f %f %f",
                 &v0, &r0, &r1, &r2, &a0, &a1, &a2) == 7 &&
          a0 > 0 && a1 > 0 && a2 > 0) {
        k0 = v0; kR[0]=r0; kR[1]=r1; kR[2]=r2;
        wP[0]=a0; wP[1]=a1; wP[2]=a2;
        writeNVS(); loadCal();
        Serial.println("✅ 已写入 NVS，立即生效（小程序下一帧就是新 kg，不用重刷/重连）");
        printCal();
      } else {
        Serial.println("❌ 格式：setkw -14500 -227000 -927000 -1138000 0.4 2.6 3.0");
      }
    } else if (cmd == "show") {
      printCal();
    } else if (cmd == "erase") {
      prefs.clear(); calOK = false; b = 0; signDir = 1.0f;
      Serial.println("✅ NVS 已清空，重启写回默认标定值");
    }
  }

  long R = sampleRaw(5);

  /* 双通道：ch1 = 方向翻正后的 R，ch2 = b
     绝不在 ESP32 里扣 -14500，实时零点交给小程序点开始时冻结 */
  float R_out = calOK ? signDir * (float)R : (float)R;
  float b_out = calOK ? b : 0.0f;
  PhyphoxBLE::write(R_out, b_out);

  Serial.print("R="); Serial.print(R);
  Serial.print("  ch1="); Serial.print(R_out, 0);
  Serial.print("  ch2(b)="); Serial.print(b_out, 2);
  Serial.println(calOK ? "" : "  (未标定)");

  PhyphoxBLE::poll();
  delay(100);   // 10Hz 推，小程序按 1 秒取 1 点
}
