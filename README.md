# Hero Ping Pong VR

<p align="center">
  <img src="docs/media/hero_banner.png" alt="Hero Ping Pong VR Banner" width="100%">
</p>

<p align="center">
  <a href="#-sobre-o-projeto--about-the-project">Sobre / About</a> •
  <a href="#-modos-de-jogo--game-modes">Modos / Modes</a> •
  <a href="#-otimizações-quest-performance--gráficos">Quest Specs</a> •
  <a href="#-oponentes--opponents">Oponentes</a> •
  <a href="#️-guia-rápido-de-build--deploy">Build & Deploy</a> •
  <a href="#-testes--ci">Testes & CI</a>
</p>

---

## 🇧🇷 / 🇺🇸 Sobre o Projeto / About the Project

**Hero Ping Pong VR** é um simulador de tênis de mesa em realidade virtual para Meta Quest (2 / Pro / 3 / 3S), com estética anime em traço de nanquim. Desenvolvido em C++17 com OpenXR nativo (sem engine), física de bola com efeito Magnus em sub-steps fixos de **480 Hz**, áudio sintetizado em tempo real via **AAudio** de baixa latência e taxa de atualização configurável até **120 Hz**.

*Hero Ping Pong VR is an anime-styled VR table tennis game for Meta Quest (2 / Pro / 3 / 3S). Native C++17 + OpenXR (no engine), 480 Hz fixed-step Magnus-effect ball physics with swept collision, real-time synthesized low-latency AAudio sound, and refresh rates up to 120 Hz.*

**Versão atual / Current version:** 1.9.3

---

## 🎬 Gameplay Preview & Trailer

<p align="center">
  <img src="docs/media/gameplay_preview.gif" alt="Gameplay Preview GIF" width="800">
</p>

> *GIFs e banner gerados via `scripts/capture_quest2_media.ps1` (ADB + Pillow).*

---

## 🎮 Modos de Jogo / Game Modes

| Modo (menu) | Descrição |
| :--- | :--- |
| **MATCH** | Partida contra a IA com regras ITTF: sets de 11, saque alternado 2-a-2, deuce 10-10 com alternância 1-a-1, melhor de 1, 3 ou 5 sets, LET na rede. |
| **MACHINE** (Training Machine) | Máquina de bolas com tipos de alimentação (topspin, backspin/chop, drive rápido, sidespin, mix aleatório) e intervalo configurável. |
| **RALLY** (Endless Rally) | Você saca e a IA devolve indefinidamente; objetivo é bater o recorde de trocas. |
| **ATTACK DBG** (Smash Practice) | A IA levanta bolas para você treinar o smash. |
| **SERVE BOT** | Saque sem parar; o robô devolve com bola alta, baixa ou mista (configurável). |
| **TARGETS** (Target Smash) | Ondas de alvos destrutíveis (garrafas, vasos, vidro, mira) com recorde de onda. |
| **SUPERHOT** | O tempo só anda quando você se move. |

**Recursos / Features**
- **Hero Time**: carregue a barra de herói durante os rallies e ative com o gatilho (+35% de potência) para tacadas "fireball" com mais velocidade e efeito.
- **Replays 3D em câmera lenta**: replay instantâneo pelo menu e replay automático de destaques (rallies épicos, smashes monstruosos, Hero Time, recordes de velocidade), com raquete "fantasma" holográfica.
- **Recordes persistentes**: maior velocidade de bola (km/h), maior rally e maior onda no modo Targets.
- **Hand tracking** opcional (XR_EXT_hand_tracking) como fallback quando o controle não está rastreado.
- **Modo raquete dupla** opcional (segunda raquete na mão não dominante) e **modo um controle**.
- Ajuste de pegada (Clássica/Caneta), borrachas (Allround / Spin Master / Speed Monster), offsets de ângulo da raquete, altura da mesa, multiplicadores de efeito, arrasto e velocidade da bola.
- Presets visuais: Yuasa Ink, Manga B&W, Tournament Clean, Superhot Crystal; contornos anime, speed lines e rastro de bola.
- Música adaptativa sintetizada e háptica nos controles.

---

## ⚡ Otimizações Quest (Performance & Gráficos)

| Parâmetro / Recurso | Especificação Técnica (configurável no menu) |
| :--- | :--- |
| **Taxa de Atualização** | 72 / 80 / 90 / 120 Hz (padrão 90 Hz; via XR_FB_display_refresh_rate quando suportado) |
| **Física da Bola** | Sub-steps fixos de 480 Hz, efeito Magnus, CCD contínuo |
| **Foveated Rendering** | FFR Off / Low / Medium / High / HighTop / Dynamic (padrão HighTop) |
| **Multiview & MSAA** | OpenXR + GL multiview, MSAA 1x / 2x / 4x |
| **CPU / GPU** | XR_EXT_performance_settings: PowerSavings / SustainedLow / SustainedHigh (padrão) / Boost |
| **Escala de Resolução** | 0.8x – 1.4x |
| **Áudio** | AAudio low-latency, 48 kHz, síntese procedural |

---

## 🏓 Oponentes / Opponents

| Oponente | Estilo de Jogo | Nível |
| :--- | :--- | :--- |
| **Smile** | Defensivo / Contra-ataque | ⭐⭐⭐ |
| **Peco** | Ofensivo / All-out attack | ⭐⭐⭐⭐⭐ |
| **Dragon** | Loop drive potente | ⭐⭐⭐⭐⭐⭐ |
| **Kong** | Velocidade extrema / Smash | ⭐⭐⭐⭐⭐⭐⭐ |

> ⚠️ Os nomes dos oponentes fazem referência a personagens de uma obra de terceiros. Antes de qualquer publicação em loja, veja `docs/review/build_security_compliance_audit.md` (seção IP/licenciamento).

---

## 🛠️ Guia Rápido de Build & Deploy

### Pré-requisitos
- Android Studio (JDK 17 / JBR), Android SDK 34, NDK 29.0.14206865, CMake 3.22+
- Meta Quest com Modo de Desenvolvedor ativado (Meta Quest Developer Hub)
- Cabo USB-C (ou adb via Wi-Fi)

### 1. Compilar e instalar
```powershell
# Build (Debug padrão; -Variant Release para release)
powershell -ExecutionPolicy Bypass -File scripts\build_apk.ps1

# Instalar e iniciar no headset (use -Serial quando houver mais de um dispositivo conectado)
powershell -ExecutionPolicy Bypass -File scripts\deploy_quest2.ps1 [-Serial <serial>]
```
Ou diretamente: `./gradlew installDebug`.

### 2. Build de release assinado
A assinatura de release é lida de variáveis de ambiente (`HPP_KEYSTORE_FILE`, `HPP_KEYSTORE_PASSWORD`, `HPP_KEY_ALIAS`, `HPP_KEY_PASSWORD`) ou de um `keystore.properties` **não versionado** na raiz (`storeFile`, `storePassword`, `keyAlias`, `keyPassword`). Sem configuração, `assembleRelease` gera um APK não assinado. **Nunca** faça commit de keystores ou senhas.

### 3. Captura de mídia (screenshots & trailer)
```powershell
powershell -ExecutionPolicy Bypass -File scripts\capture_quest2_media.ps1 -Action screenshot
powershell -ExecutionPolicy Bypass -File scripts\capture_quest2_media.ps1 -Action record -Seconds 25
powershell -ExecutionPolicy Bypass -File scripts\capture_quest2_media.ps1 -Action trailer
```
Requer Python 3 + Pillow. Capturas brutas ficam em `docs/media/raw/` (ignorado pelo Git).

---

## 🧪 Testes & CI

Suite de testes C++17 do núcleo (física, IA, regras, settings, UI, háptica), sem dependências do Android:
```bash
g++ -std=c++17 -O2 -Wall -Wextra -Werror -Iapp/src/main/cpp tests/test_core_suite.cpp \
  app/src/main/cpp/{Physics,AiOpponent,GameLogic,Settings,VrUi,Haptics}.cpp -o test_core_suite && ./test_core_suite
```
O workflow `.github/workflows/ci.yml` executa: gate de segredos/arquivos proibidos, a suite com `-Werror` e com ASan+UBSan, e compila/roda cada `tests/sim/*.cpp` como binário próprio.

---

## 📜 Licença
Nenhuma licença foi definida ainda (não há arquivo `LICENSE` no repositório). Até que uma seja adicionada, todos os direitos são reservados ao autor.
