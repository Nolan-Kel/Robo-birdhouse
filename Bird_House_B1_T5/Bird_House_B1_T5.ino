#include <SPI.h>
#include <SD.h>
#include <Arducam_Mega.h>

#if defined(ARDUINO_PORTENTA_C33)
#include <WiFiC3.h>
#elif defined(ARDUINO_UNOWIFIR4)
#include <WiFiS3.h>
#endif

// --- Hardware Pins ---
const int CAM_CS = 7;
const int SD_CS = 10;
const int PIR_PIN = 2;

// --- Configuration ---
char ssid[] = "Maple248";
char pass[] = "Starbright123$";
const char* board2_IP = "10.0.0.102"; 
const uint16_t port = 8080;
const char* fileNameStr = "capture.jpg";

// --- Global Objects & Variables ---
Arducam_Mega myCAM(CAM_CS);
volatile bool motionTriggered = false;

void wakeUpRoutine() {
  motionTriggered = true;
}

void setup() {
  Serial.begin(115200);
  SPI.begin();
  
  pinMode(SD_CS, OUTPUT);
  digitalWrite(SD_CS, HIGH);
  pinMode(CAM_CS, OUTPUT);
  digitalWrite(CAM_CS, HIGH);

  Serial.print("Initializing SD Card... ");
  if (!SD.begin(SD_CS)) {
    Serial.println("Failed!");
    while (1);
  }
  Serial.println("Ready.");

  Serial.print("Initializing 3MP Camera (QXGA Low-Light)... ");
  myCAM.begin();
  configure3MPLowLightQXGA();
  Serial.println("Ready.");

  pinMode(PIR_PIN, INPUT);
  attachInterrupt(digitalPinToInterrupt(PIR_PIN), wakeUpRoutine, RISING);
  
  Serial.println("\nSystem Armed. Waiting for motion...");
}

void loop() {
  if (motionTriggered) {
    Serial.println("\n--- MOTION DETECTED ---");
    
    takePictureAndSave();
    connectToWiFi();
    sendToBoard2(fileNameStr);
    delay(2000);
    
    Serial.println("Shutting down WiFi module...");
    WiFi.disconnect();
    WiFi.end();
    
    Serial.println("Entering 60-second cooldown...");
    motionTriggered = false;
    delay(60000); 
    
    Serial.println("\nSystem Armed. Waiting for motion...");
  }
}

// ---------------------------------------------------------
// FUNCTION: 3MP (OV2640) Low-Light QXGA Configuration
// ---------------------------------------------------------
void configure3MPLowLightQXGA() {
  // Enable Auto-Exposure & Auto-ISO so OV2640 activates slow-shutter Night Mode
  myCAM.setAutoExposure(1);
  delay(20);
  myCAM.setAutoISOSensitive(1);
  delay(20);
  myCAM.setAutoWhiteBalance(1);
  delay(20);

  // Max +3 EV forces longest integration time at full 3MP readout
  myCAM.setEV(CAM_EV_LEVEL_3);
  delay(20);

  // Lift shadows (+3 brightness) while keeping contrast slightly moderated (+2)
  // so shadow detail isn't crushed before Python's gamma/autocontrast pipeline
  myCAM.setBrightness(CAM_BRIGHTNESS_LEVEL_3);
  delay(20);
  myCAM.setContrast(CAM_CONTRAST_LEVEL_2);
  delay(20);

  // Use HIGH_QUALITY (or DEFAULT_QUALITY if file exceeds ~250KB for Google Apps Script)
  myCAM.setImageQuality(HIGH_QUALITY);
  delay(20);
}

// ---------------------------------------------------------
// Helper: Drain camera FIFO buffer in 256-byte chunks
// ---------------------------------------------------------
void flushCameraFIFO() {
  while (myCAM.getReceivedLength()) {
    myCAM.readByte();
  }
}

// ---------------------------------------------------------
// FUNCTION: Capture and Save (Full 3MP QXGA)
// ---------------------------------------------------------
void takePictureAndSave() {
  configure3MPLowLightQXGA();

  // Keep warm-up frames in QXGA so the OV2640 preserves its full-resolution
  // PLL clock divider and Night Mode exposure integration
  Serial.println("Metering low light at QXGA (4 warm-up frames)...");
  for (int i = 0; i < 4; i++) {
    myCAM.takePicture(CAM_IMAGE_MODE_QXGA, CAM_IMAGE_PIX_FMT_JPG);
    flushCameraFIFO();
    delay(350); // Longer settle time for full 3MP slow-shutter readout
  }

  Serial.println("Snapping final QXGA photo...");
  myCAM.takePicture(CAM_IMAGE_MODE_QXGA, CAM_IMAGE_PIX_FMT_JPG);

  if (SD.exists(fileNameStr)) {
    SD.remove(fileNameStr);
  }

  File imgFile = SD.open(fileNameStr, FILE_WRITE);
  if (!imgFile) {
    Serial.println("Error: File open failed.");
    return;
  }

  uint32_t imgLen = myCAM.getTotalLength();
  Serial.print("Saving QXGA image... Size: ");
  Serial.print(imgLen);
  Serial.println(" bytes.");

  // 512-byte buffered SD writes to handle large QXGA JPEGs rapidly
  uint8_t buf[512];
  while (myCAM.getReceivedLength()) {
    uint32_t toRead = min((uint32_t)sizeof(buf), myCAM.getReceivedLength());
    for (uint32_t i = 0; i < toRead; i++) {
      buf[i] = myCAM.readByte();
    }
    imgFile.write(buf, toRead);
  }

  imgFile.close();
  Serial.println("QXGA image saved to SD card!");
}

// ---------------------------------------------------------
// FUNCTION: Connect to WiFi
// ---------------------------------------------------------
void connectToWiFi() {
  Serial.print("Waking up WiFi and connecting to ");
  Serial.print(ssid);
  
  if (WiFi.status() == WL_NO_MODULE) {
    Serial.println("\nWiFi module failed!");
    return;
  }

  int wifiStatus = WL_IDLE_STATUS;
  while (wifiStatus != WL_CONNECTED) {
    Serial.print(".");
    wifiStatus = WiFi.begin(ssid, pass);
    if (wifiStatus != WL_CONNECTED) {
      delay(3000);
    }
  }
  
  Serial.println("\nConnected to WiFi! Stabilizing network...");
  delay(1000); 
}

// ---------------------------------------------------------
// FUNCTION: Transfer to Board 2 (Chunked with pacing for large QXGA files)
// ---------------------------------------------------------
void sendToBoard2(const char* filename) {
  File myFile = SD.open(filename, FILE_READ);
  if (!myFile) {
    Serial.println("Error: File to transfer does not exist.");
    return;
  }

  WiFiClient client;
  Serial.print("Connecting to Board 2 at ");
  Serial.print(board2_IP);
  Serial.print(":");
  Serial.println(port);
  
  if (client.connect(board2_IP, port)) {
    Serial.println("Connected! Streaming QXGA data...");

    uint8_t buffer[1024];
    size_t bytesRead;
    unsigned long startTime = millis();

    while (myFile.available()) {
      bytesRead = myFile.read(buffer, sizeof(buffer));
      client.write(buffer, bytesRead);
      delay(2); // Prevents overflowing UNO R4 / Portenta WiFi SPI ring buffer on 200KB+ files
    }

    client.flush();
    delay(200);
    client.stop();
    Serial.print("Transfer complete in ");
    Serial.print((millis() - startTime) / 1000.0);
    Serial.println(" seconds.");
  } else {
    Serial.println("Error: Connection to Board 2 failed.");
  }
  
  myFile.close();
}
