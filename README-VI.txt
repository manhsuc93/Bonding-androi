SUCPRO 5G BONDING - ANDROID REPLACEMENT FILES

Repo đích: https://github.com/manhsuc93/Bonding-androi
Branch: main

THAY THẾ / THÊM ĐÚNG ĐƯỜNG DẪN:
1) Thay build.gradle ở thư mục gốc repo bằng build.gradle trong gói.
2) Thay settings.gradle ở thư mục gốc repo bằng settings.gradle trong gói.
3) Thêm codemagic.yaml vào thư mục gốc repo (cùng cấp build.gradle).
4) Thay src/main/res/values/strings.xml bằng file trong gói.

KHÔNG thay:
- applicationId / namespace (vẫn com.dimadesu.bondbunny để giữ định danh ứng dụng hiện có).
- src/main/AndroidManifest.xml.
- srtla/, srtla-lib/, mã nguồn Kotlin/Java/C++.
- LICENSE.txt / thông báo AGPL-3.0.
- các icon đã có trong src/main/res/mipmap-* và drawable.

BUILD:
Workflow này tạo APK debug cài thử, không yêu cầu keystore riêng. Codemagic cần đọc được repo và hỗ trợ instance linux_x2. Artifact dự kiến: build/outputs/apk/debug/*.apk.

LƯU Ý:
- Đây là gói file thay thế dựa trên cấu hình hiện tại đọc được từ GitHub; chưa chạy Gradle build trong môi trường này.
- APK debug có thể cài thử trực tiếp nhưng không phải bản phát hành Google Play.
- Muốn build release đã ký cần cấu hình Android keystore trong Codemagic và khai báo android_signing theo tên keystore đã tạo.
- Gói này chưa sửa giao thức SRTLA, chưa tích hợp endpoint server và chưa chứng minh bonding hoạt động trên thiết bị thật.
