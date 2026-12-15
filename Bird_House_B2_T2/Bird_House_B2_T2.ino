#include <SPI.h>
#include <SD.h>

#if defined(ARDUINO_PORTENTA_C33)
#include <WiFiC3.h>
#elif defined(ARDUINO_UNOWIFIR4)
#include <WiFiS3.h>
#endif

#include <WiFiSSLClient.h>

// --- E-Ink Library ---
#include <GxEPD2_BW.h>
GxEPD2_BW<GxEPD2_420_GDEY042T81, GxEPD2_420_GDEY042T81::HEIGHT / 8> display(GxEPD2_420_GDEY042T81(/*CS=*/ 8, /*DC=*/ 9, /*RST=*/ 6, /*BUSY=*/ 5));

// --- Hardware Pins (CRITICAL FOR E-INK & SD HARMONY) ---
const int SD_CS = 4;
const int EINK_CS_PIN = 8; 

// --- WiFi Configuration ---
char ssid[] = "Maple248";
char pass[] = "Starbright123$";
int wifiStatus = WL_IDLE_STATUS;

// --- TCP Server Configuration ---
const uint16_t port = 8080;
WiFiServer server(port);

// --- GAS & Python Configuration ---
WiFiSSLClient sslClient; 
const char* gasServer = "script.google.com";
const char* gasUri = "/macros/s/AKfycbw6Yd4qgZmIBtwsNKGafOjLgrY1ePUQEiAJ6bCdbVlzmkP9owluiPCtITms0cE6o7BQ/exec"; 
const char* pythonHost = "nolkel1.pythonanywhere.com";
const char* pythonBmpPath = "/latest.bmp";

// Function prototypes
void postToGAS(const char* filename);
bool downloadBmpToSD(const char* filename);
void drawBmpFromSD(const char *filename, int16_t x, int16_t y);
uint16_t read16(File& f);
uint32_t read32(File& f);

void setup() {
  Serial.begin(115200);
  while (!Serial);

  // 1. ISOLATE SPI DEVICES
  pinMode(SD_CS, OUTPUT);
  digitalWrite(SD_CS, HIGH);
  pinMode(EINK_CS_PIN, OUTPUT);
  digitalWrite(EINK_CS_PIN, HIGH);

  Serial.print("Initializing SD card...");
  if (!SD.begin(SD_CS)) {
    Serial.println("Initialization failed!");
    while (true); 
  }
  Serial.println("SD card initialized.");

  // Initialize E-Ink Display
  display.init(115200, true, 2, false);
  
  if (WiFi.status() == WL_NO_MODULE) {
    Serial.println("Communication with WiFi module failed!");
    while (true);
  }

  while (wifiStatus != WL_CONNECTED) {
    Serial.print("Attempting to connect to SSID: ");
    Serial.println(ssid);
    wifiStatus = WiFi.begin(ssid, pass);
    delay(5000);
  }
  
  Serial.println("Connected to WiFi");
  Serial.print("Board 2 IP Address: ");
  Serial.println(WiFi.localIP());

  server.begin();
  Serial.println("Listening for incoming image transfers from Board 1...");
}

void loop() {
  WiFiClient client = server.available();

  if (client) {
    Serial.println("\nBoard 1 connected. Receiving raw capture...");
    
    if (SD.exists("recv_img.jpg")) {
      SD.remove("recv_img.jpg");
    }

    File myFile = SD.open("recv_img.jpg", FILE_WRITE);
    if (!myFile) {
      Serial.println("Error: Could not create file on SD card.");
      client.stop();
      return;
    }

    uint8_t buffer[512];
    while (client.connected() || client.available()) {
      while (client.available() > 0) {
        int bytesRead = client.read(buffer, sizeof(buffer));
        if (bytesRead > 0) {
          myFile.write(buffer, bytesRead);
        }
      }
    }
    myFile.close();
    client.stop();
    Serial.println("Image saved as 'recv_img.jpg'!");
    
    // STEP 1: Upload raw image to GAS (which forwards/processes to PythonAnywhere)
    Serial.println("Sending image to GAS...");
    postToGAS("recv_img.jpg");

    // Give PythonAnywhere 3 seconds to finish dithering & saving latest.bmp
    Serial.println("Waiting for Python BMP processing...");
    delay(3000);
    
    // STEP 2: Download processed BMP from Python
    Serial.println("Downloading processed E-Ink BMP...");
    if (downloadBmpToSD("latest.bmp")) {
       Serial.println("SUCCESS! BMP downloaded.");
       
       // STEP 3: Wake display cleanly & draw to the E-Ink Display
       Serial.println("Drawing to E-Ink display...");
       display.init(115200, false, 2, false); // Ensures clean wake-up after hibernate()
       display.setFullWindow();
       display.firstPage();
       do {
         display.fillScreen(GxEPD_WHITE);
         drawBmpFromSD("latest.bmp", 0, 0);
       } while (display.nextPage());
       
       display.hibernate();
       Serial.println("E-Ink update complete!");

    } else {
       Serial.println("Failed to fetch the processed BMP.");
    }
    
    Serial.println("\nWaiting for next transfer from Board 1...");
  }
}

// --- Upload raw JPG to Apps Script ---
void postToGAS(const char* filename) {
  File imgFile = SD.open(filename, FILE_READ);
  if (!imgFile) return;

  uint32_t fileSize = imgFile.size();
  uint32_t base64Len = ((fileSize + 2) / 3) * 4;
  char bodyPrefix[64];
  const char base64_chars[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
  
  snprintf(bodyPrefix, sizeof(bodyPrefix), "filename=%s&mimetype=image/jpeg&data=", filename);
  uint32_t contentsLength = strlen(bodyPrefix) + base64Len;

  if (!sslClient.connect(gasServer, 443)) {
    Serial.println(F("Connection to GAS failed."));
    imgFile.close();
    return;
  }

  sslClient.print(F("POST "));
  sslClient.print(gasUri);
  sslClient.print(F(" HTTP/1.1\r\nHost: "));
  sslClient.print(gasServer);
  sslClient.print(F("\r\nConnection: close\r\nContent-Length: "));
  sslClient.print(contentsLength);
  sslClient.print(F("\r\nContent-Type: application/x-www-form-urlencoded\r\n\r\n"));
  sslClient.print(bodyPrefix);

  uint8_t in[3];
  uint8_t count = 0;
  uint8_t chunkBuffer[256];
  uint16_t bufIndex = 0;
  
  while (imgFile.available()) {
    in[count++] = imgFile.read();
    if (count == 3) {
      chunkBuffer[bufIndex++] = base64_chars[(in[0] & 0xFC) >> 2];
      chunkBuffer[bufIndex++] = base64_chars[((in[0] & 0x03) << 4) + ((in[1] & 0xF0) >> 4)];
      chunkBuffer[bufIndex++] = base64_chars[((in[1] & 0x0F) << 2) + ((in[2] & 0xC0) >> 6)];
      chunkBuffer[bufIndex++] = base64_chars[in[2] & 0x3F];
      count = 0;

      if (bufIndex >= 252) {
        sslClient.write(chunkBuffer, bufIndex);
        bufIndex = 0;
      }
    }
  }

  if (count > 0) {
    chunkBuffer[bufIndex++] = base64_chars[(in[0] & 0xFC) >> 2];
    if (count == 1) {
      chunkBuffer[bufIndex++] = base64_chars[(in[0] & 0x03) << 4];
      chunkBuffer[bufIndex++] = '=';
      chunkBuffer[bufIndex++] = '=';
    } else {
      chunkBuffer[bufIndex++] = base64_chars[((in[0] & 0x03) << 4) + ((in[1] & 0xF0) >> 4)];
      chunkBuffer[bufIndex++] = base64_chars[(in[1] & 0x0F) << 2];
      chunkBuffer[bufIndex++] = '=';
    }
  }

  if (bufIndex > 0) {
    sslClient.write(chunkBuffer, bufIndex);
  }

  sslClient.flush();
  imgFile.close();

  // Wait for GAS to actually finish processing and return its HTTP response
  uint32_t startTime = millis();
  while (!sslClient.available() && (millis() - startTime < 20000)) {
    delay(50);
  }
  while (sslClient.available()) {
    sslClient.read(); // Drain response so GAS completes its script execution
  }
  
  sslClient.stop(); 
  Serial.println(F("Payload sent to GAS successfully."));
}

// --- Download processed BMP from PythonAnywhere ---
bool downloadBmpToSD(const char* filename) {
  if (!sslClient.connect(pythonHost, 443)) return false;

  sslClient.print("GET ");
  sslClient.print(pythonBmpPath);
  sslClient.println(" HTTP/1.0");
  sslClient.print("Host: ");
  sslClient.println(pythonHost);
  sslClient.println("Connection: close\r\n");

  unsigned long timeout = millis();
  while (!sslClient.available()) {
    if (millis() - timeout > 15000) { 
      sslClient.stop();
      return false;
    }
  }

  if (!sslClient.find("\r\n\r\n")) {
    sslClient.stop();
    return false;
  }

  if (SD.exists(filename)) SD.remove(filename);

  File bmpFile = SD.open(filename, FILE_WRITE);
  if (!bmpFile) {
    sslClient.stop();
    return false;
  }

  uint8_t buffer[512];
  size_t totalBytes = 0;

  while (sslClient.connected() || sslClient.available()) {
    int bytesRead = sslClient.read(buffer, sizeof(buffer));
    if (bytesRead > 0) {
      bmpFile.write(buffer, bytesRead);
      totalBytes += bytesRead;
    }
  }

  bmpFile.close();
  sslClient.stop();
  return (totalBytes > 0);
}

// --- Helper Functions to read BMP from SD ---
uint16_t read16(File& f) {
  uint16_t result;
  ((uint8_t *)&result)[0] = f.read();
  ((uint8_t *)&result)[1] = f.read();
  return result;
}

uint32_t read32(File& f) {
  uint32_t result;
  ((uint8_t *)&result)[0] = f.read();
  ((uint8_t *)&result)[1] = f.read();
  ((uint8_t *)&result)[2] = f.read();
  ((uint8_t *)&result)[3] = f.read();
  return result;
}

// --- E-Ink 1-Bit BMP Parser (Auto-detects palette polarity) ---
void drawBmpFromSD(const char *filename, int16_t x, int16_t y) {
  File bmpFile = SD.open(filename, FILE_READ);
  if (!bmpFile) {
    Serial.println("Error: BMP File not found on SD.");
    return;
  }

  if (read16(bmpFile) != 0x4D42) {
    Serial.println("Error: File is not a valid BMP.");
    bmpFile.close();
    return;
  }

  read32(bmpFile); // filesize
  read32(bmpFile); // creator bytes
  uint32_t bmpImageoffset = read32(bmpFile);
  uint32_t dibHeaderSize  = read32(bmpFile);
  int32_t bmpWidth        = (int32_t)read32(bmpFile);
  int32_t bmpHeight       = (int32_t)read32(bmpFile);

  if (read16(bmpFile) != 1) {
    Serial.println("Error: Invalid BMP planes.");
    bmpFile.close();
    return;
  }

  uint16_t bmpDepth = read16(bmpFile);
  if (bmpDepth != 1) {
    Serial.print("Error: Expected 1-bit BMP, got: ");
    Serial.println(bmpDepth);
    bmpFile.close();
    return;
  }

  // Read the 2-entry BMP color palette right after the DIB header
  // Entry 0 = color for bit '0', Entry 1 = color for bit '1'
  bmpFile.seek(14 + dibHeaderSize);
  uint32_t color0 = read32(bmpFile); // BGRA for bit 0
  uint32_t color1 = read32(bmpFile); // BGRA for bit 1

  uint8_t lum0 = ((color0 & 0xFF) + ((color0 >> 8) & 0xFF) + ((color0 >> 16) & 0xFF)) / 3;
  uint8_t lum1 = ((color1 & 0xFF) + ((color1 >> 8) & 0xFF) + ((color1 >> 16) & 0xFF)) / 3;

  // Map bit '1' (fg) and bit '0' (bg) to their true E-Ink colors
  uint16_t fgColor = (lum1 > lum0) ? GxEPD_WHITE : GxEPD_BLACK;
  uint16_t bgColor = (lum1 > lum0) ? GxEPD_BLACK : GxEPD_WHITE;

  bool flip = true;
  if (bmpHeight < 0) {
    bmpHeight = -bmpHeight;
    flip = false;
  }

  // 1-bit BMP rows are padded to 4-byte boundaries (52 bytes for 400px wide)
  uint32_t rowSize = ((bmpWidth + 31) / 32) * 4;
  uint8_t rowBuf[64];

  for (int32_t row = 0; row < bmpHeight; row++) {
    int32_t fileRow = flip ? (bmpHeight - 1 - row) : row;
    bmpFile.seek(bmpImageoffset + (fileRow * rowSize));
    bmpFile.read(rowBuf, rowSize);

    display.drawBitmap(x, y + row, rowBuf, bmpWidth, 1, fgColor, bgColor);
  }

  bmpFile.close();
}
