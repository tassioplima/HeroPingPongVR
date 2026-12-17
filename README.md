# Hero Ping Pong VR

<p align="center">
  <img src="docs/media/hero_banner.png" alt="Hero Ping Pong VR Banner" width="100%">
</p>

<p align="center">
  <a href="#-sobre--about">Sobre / About</a> •
  <a href="#-otimizações-quest-2">Quest 2 Specs</a> •
  <a href="#-personagens--opponents">Oponentes</a> •
  <a href="#-instalação--build">Build & Deploy</a> •
  <a href="#-captura-de-mídia--github-ops">Mídia & Ops</a>
</p>

---

## 🇧🇷 / 🇺🇸 Sobre o Projeto / About the Project

**Hero Ping Pong VR** é um simulador de tênis de mesa em realidade virtual de alta performance para Meta Quest 2, inspirado no universo dramático e competitivo de *Ping Pong the Animation*. Desenvolvido em OpenXR nativo com motor de física **Magnus Physics 480Hz**, o jogo entrega rotação de bola ultrarrealista, áudio espacial **AAudio Low-Latency** e taxa de atualização nativa de **120Hz**.

*Hero Ping Pong VR is a high-performance VR table tennis simulator for Meta Quest 2, inspired by Ping Pong the Animation. Built with native OpenXR and 480Hz Magnus Physics engine, delivering ultra-realistic spin, low-latency audio, and native 120Hz refresh rate.*

---

## 🎬 Gameplay Preview & Trailer

<p align="center">
  <img src="docs/media/gameplay_preview.gif" alt="Gameplay Preview GIF" width="800">
</p>

> *Mini-trailer e GIFs gerados automaticamente via script ADB & Pillow em `scripts/capture_quest2_media.ps1`.*

---

## ⚡ Otimizações Quest 2 (Performance & Gráficos)

| Parâmetro / Recurso | Especificação Técnica | Benefício no Quest 2 |
| :--- | :--- | :--- |
| **Taxa de Atualização** | 72Hz / 80Hz / 90Hz / **120Hz** (Nativo) | Fluidez extrema e latência de movimento imperceptível |
| **Física da Bola** | **Magnus Physics 480Hz** | Cálculo preciso de efeito (spin), atrito e ventilação |
| **Foveated Rendering** | FFR (Fixed Foveated Rendering) - Alto | Economia de GPU nas bordas da visão |
| **Multiview & MSAA** | OpenXR Multiview + 4x MSAA | Renderização estéreo otimizada sem perda de nitidez |
| **CPU / GPU Boost** | Nivel 4 (Max Performance Lock) | Eliminação de stuttering em trocas rápidas de bola |
| **Áudio** | AAudio / OpenSL ES Low-Latency (< 15ms) | Sincronia perfeita entre o som da raquete e da mesa |

---

## 🏓 Oponentes (*Ping Pong the Animation*)

| Oponente | Estilo de Jogo | Personalidade | Nível de Dificuldade |
| :--- | :--- | :--- | :--- |
| **Smile (Tsukimoto)** | Defensivo / Contra-Ataque | Frio, calculista, joga por tédio | ⭐⭐⭐ |
| **Peco (Hoshino)** | Ofensivo / All-Out Attack | Apaixonado, imprevisível, herói da infância | ⭐⭐⭐⭐⭐ |
| **Dragon (Kong Wenge)** | Destruidor / Loop Drive | Expatriado chinês implacável e potente | ⭐⭐⭐⭐⭐⭐ |
| **Kong / Kazama (Dragon)** | Velocidade Extrema / Smashing | Agilidade sobre-humana e reflexos de aço | ⭐⭐⭐⭐⭐⭐⭐ |

---

## 🛠️ Guia Rápido de Build & Deploy (Quest 2)

### Pré-requisitos
- Android Studio / SDK Platform-Tools (ADB instalado e no PATH)
- Meta Quest 2 com Modo de Desenvolvedor ativado via Meta Quest Developer Hub (MQDH)
- Cabo USB-C Link de alta velocidade

### 1. Compilar e Instalar via Gradle
```bash
# Conecte o Quest 2 via USB e verifique a conexão adb
adb devices

# Compilar o APK de Debug otimizado para Quest 2 e instalar direto no headset
./gradlew installDebug
```

### 2. Captura Automatizada de Mídia (Screenshots & Trailer)
O projeto conta com uma ferramenta de automação em `scripts/capture_quest2_media.ps1`:

```powershell
# Capturar screenshot limpo (recorta automaticamente o olho esquerdo estéreo para 16:9)
powershell -ExecutionPolicy Bypass -File scripts\capture_quest2_media.ps1 -Action screenshot

# Gravar gameplay do Quest 2 (25 segundos)
powershell -ExecutionPolicy Bypass -File scripts\capture_quest2_media.ps1 -Action record -Seconds 25

# Compilar assets e gerar preview GIF para o GitHub README
powershell -ExecutionPolicy Bypass -File scripts\capture_quest2_media.ps1 -Action trailer
```

---

## 📜 Licença
Distribuído sob a licença MIT. Veja [LICENSE](LICENSE) para mais detalhes.
