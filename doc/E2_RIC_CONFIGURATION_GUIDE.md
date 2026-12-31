# Guia de Configuração: Simu5G/OMNeT++ ↔ RIC (E2AP/E2SM-KPM/E2SM-RC)

Guia de referência geral do E2 Agent do Simu5G v1.6.0 e sua integração com um
Near-RT RIC real. Consolida em um único lugar o que está espalhado pelos
documentos individuais de `doc/fixes/` — comece por aqui para entender o
sistema como um todo; aprofunde pelos links quando precisar do detalhe
completo de uma mudança específica (código, logs de validação, alternativas
consideradas).

**Estado no momento em que este guia foi escrito (atualizado 2026-08-31):**
cenário `E2Demo` validado ao vivo, ponta a ponta, com xApp real e RIC real —
Style 1 (PRB usage de célula) e Style 2 (delay/PDR não-GBR + QFI por UE, ver
§4.3) ambos confirmados com dados reais do tráfego simulado (não valores
fixos). RIC CONTROL (E2SM-RC Style 2/Action 6 — quota de PRB por UE)
implementado e **validado ao vivo dos dois lados**: contra um harness C++
próprio (`fake_ric_control_client`/`qos_scheduler_xapp`, sem precisar do RIC
docker) e contra o `oran-sc-ric` real com a xApp de referência de terceiro
(`simple_rc_xapp.py`, praticamente inalterada) — os dois bugs de terceiro que
antes bloqueavam essa xApp (envelope E2AP e payload E2SM-RC, §3.5) foram
contornados com dois binários C++ novos que ela chama por baixo. Existe
também uma xApp única (`qos_scheduler_xapp`) que fecha o ciclo
observar→decidir→controlar com dados reais (latência+PDR+QFI → política de
PRB), ver §5.7. Ver §6 e `doc/fixes/README.md` para o histórico completo.

---

## 1. Visão geral da arquitetura

Três sistemas independentes, conectados por dois protocolos reais (não
simulados):

```
┌─────────────────────────────┐         E2AP v02.00           ┌──────────────────────────────┐
│   Simu5G / OMNeT++           │◄──────────────────────────────►│   oran-sc-ric (docker)        │
│   (simulação de eventos       │   SCTP real, porta 36421       │                                │
│    discretos + 1 socket        │   (RealTimeScheduler)          │  e2term ─ e2mgr ─ rtmgr_sim   │
│    SCTP real)                  │                                │  submgr ─ appmgr ─ dbaas      │
│                                │                                │                                │
│  gNB                           │                                └───────────────┬───────────────┘
│   └─ E2AgentApp ──────────────┘                                                  │ RMR + REST
│        │ lê KPIs de                                                              │ (porta HTTP +
│        ▼                                                                         │  rmr_port da xApp)
│  BaseStationStatsCollector                                                       ▼
│   └─ UeStatsCollector (por UE)                                       ┌────────────────────────┐
│        ▲                                                             │  xApp (kpm_mon_xapp.py) │
│        │ tráfego real da simulação                                   │  subscreve Style 1/2,   │
│  UEs (VoipSender) → gNB → server                                     │  imprime as indicações  │
└─────────────────────────────┘                                       └────────────────────────┘
```

**Simu5G/OMNeT++** roda a simulação de rede 5G NR normalmente (UEs, gNB,
tráfego), mas o módulo `E2AgentApp` do gNB abre um socket SCTP **real** (não
simulado) para o RIC, usando o `RealTimeScheduler` do INET para intercalar
I/O real com o laço de eventos discretos. Ele fala **E2AP v02.00** encapsulado
em SCTP, com dois Service Models na mesma sessão: **E2SM-KPM v4.00**
(monitoramento — RAN Function 2) e **E2SM-RC** (controle — RAN Function 3),
através da biblioteca C++ `e2sim` (linkada estaticamente) mais duas bibliotecas
bridge irmãs (`kpm_bridge`, `rc_bridge`).

**oran-sc-ric** é a distribuição de teste do O-RAN-SC Near-RT RIC, rodando
como stack Docker Compose: `e2term` (termina o E2AP/SCTP), `e2mgr` (gerencia o
estado de conexão dos E2 Nodes), `submgr` (gerencia subscrições KPM),
`rtmgr_sim` (simulador de tabela de rotas RMR), `appmgr`/`dbaas` (suporte).

**xApps** rodam dentro do container `python_xapp_runner`, falam com o RIC via
REST (para subscrever) e RMR (para receber indicações), usando a biblioteca
`ricxappframe`. A xApp de referência usada em todos os testes é
`kpm_mon_xapp.py`.

**Fluxo de dados de uma indicação Style 2, ponta a ponta:**

1. UE gera tráfego real (VoIP UL) → RLC/MAC/PDCP da UE e do gNB processam →
   `UeStatsCollector` da UE acumula delay/PDR; em paralelo, a camada SDAP
   (`NrSdap`/`DrbTable`) já sabe o QFI do DRB default daquele UE, configurado
   estaticamente via `drbConfig` (§2.4).
2. `E2AgentApp` (a cada `reportingPeriod`, default 1s) lê
   `UeStatsCollector::get_{dl,ul}_nongbr_{delay,pdr}_ue()` e
   `NrSdap::getDrbTable().getDefaultDrbQfi(macNodeId)`.
3. `kpm_bridge_style2_message()` codifica isso em ASN.1 Aligned PER —
   `IndicationMessage-Format1` (o mesmo formato genérico do Style 1; é a
   *assinatura*, não a indicação, que usa `ActionDefinition-Format2` pra
   endereçar o UE, ver §4.4/§4.6).
4. `e2sim` monta o `RICindication` (E2AP) e manda pela SCTP real.
5. `e2term` recebe, `rtmgr_sim` já tinha registrado pra qual `(endereço,
   porta RMR)` da xApp rotear essa subscrição — a mensagem é entregue via RMR.
6. `kpm_mon_xapp.py` recebe, decodifica com `asn1tools` (Python), imprime.

**Fluxo de dados de uma RIC CONTROL (Style 2/Action 6), sentido oposto:**

1. Uma xApp (ou modelo de IA) decide uma quota de PRB pra um UE e manda uma
   `RICcontrolRequest` — via REST+RMR pro `e2term`, que roteia pro E2 Node
   certo pelo `meid` (não passa pelo `rtmgr_sim`/`xapp-subscription-handle`
   como as indicações — control é RMR direto, sem registro de rota prévio).
2. `e2sim` decodifica o E2AP, despacha pro `sm_callback` registrado na RAN
   Function 3 (`E2AgentApp::onControlRequest`).
3. `rc_bridge_decode_control_request()` decodifica o `RANParameter` tree
   (Style 2/Action 6), extrai `MacNodeId` + `min`/`max`/`dedicatedPrbRatio`.
4. `E2AgentApp` chama `LteMacEnbD2D::setRrmPolicy()` — grava a política num
   mapa por-UE, e manda de volta um `RICcontrolAcknowledge` (ou `Failure`).
5. No próximo TTI, se o scheduler do gNB for `RicManagedScheduler` (§2.6), a
   política é lida do mapa e aplicada — um `maxPrbRatio` baixo reduz de
   verdade a cota de bytes/PRBs concedida àquele UE.

**Um segundo caminho, sem o RIC docker:** o `E2AgentApp` fala E2AP/SCTP real
independente de quem está do outro lado — o mesmo protocolo pode ser testado
contra um pequeno servidor SCTP próprio, em C++, no lugar do `oran-sc-ric`
inteiro. É o papel de `fake_ric_control_client`/`qos_scheduler_xapp`
(`e2sim/e2sm_examples/rc_e2sm/bridge/test/`, ver §5.7): fazem o papel de RIC
(Setup, Subscription, Indication, Control) usando os mesmos encoders/
decoders reais (`encode_e2apv1.cpp`, `kpm_bridge`, `rc_bridge`), sem depender
do SubMgr/RMR/e2term do `oran-sc-ric`. Útil pra testar mudanças no `E2AgentApp`
rapidamente (sem subir a stack docker inteira) e pra fechar o ciclo
observar→decidir→controlar numa xApp única (§5.7).

---

## 2. Configuração do Simu5G/OMNeT++

### 2.1 Workspace e build

Workspace `opp_env` em `$HOME/Documentos/omnet_simu_1.6.0/`
(OMNeT++ 6.2.0 + INET 4.5.4, geridos via Nix). Não há variáveis de ambiente do
OMNeT++/INET fora desse workspace nesta máquina — todo comando de build/run
precisa passar por `opp_env`:

```sh
# build (não-interativo)
opp_env run -w $HOME/Documentos/omnet_simu_1.6.0 -c '
  cd Simu5G/src
  make -j$(nproc)
'
```

`E2AgentApp.cc`/`.h` (`src/simu5g/apps/e2agent/`) são os únicos consumidores
do `kpm_bridge` dentro do Simu5G — nenhum outro arquivo do core precisa mudar
para trabalhar com o E2.

### 2.2 Parâmetros NED do `E2AgentApp` (`E2AgentApp.ned`)

| Parâmetro | Default | Significado |
|---|---|---|
| `ricAddress` | `"127.0.0.1"` | endereço do `e2term` |
| `ricPort` | `36421` | porta SCTP do `e2term` |
| `localPort` | `36422` | porta local de origem da conexão SCTP |
| `gnbId` | `"00000000"` | 8 hex chars (4 bytes) — identidade do gNB no `GlobalE2node-ID` |
| `plmnId` | `"00101"` | 5-6 dígitos (MCC+MNC) |
| `statsCollectorModule` | `"^.collector"` | caminho pro `BaseStationStatsCollector` irmão |
| `macModule` | `"^.cellularNic.mac"` | caminho pro `LteMacEnbD2D` irmão — usado só pra aplicar políticas de RIC CONTROL (§2.6) |
| `sdapModule` | `"^.cellularNic.sdap"` | caminho pro `NrSdap` irmão — usado só pra ler o QFI do DRB default de cada UE (Style 2, §4.3). Submódulo condicional (`hasSdap`); ausente = QFI reportado como `-1` |
| `reportingPeriod` | `1s` | intervalo entre indicações depois de uma subscrição ativa |

O módulo só existe no gNB se `hasRniSupport && hasE2Support` (`eNodeB.ned`).

### 2.3 Pré-requisitos de RNI support (importante, fonte de um bug real — §6)

O `E2AgentApp` lê dados de `BaseStationStatsCollector`/`UeStatsCollector`, que
só existem/são alimentados se o **RNI support** estiver ligado nos dois lados,
e em **dois níveis** cada (nó + NIC):

```ini
# gNB
*.gnb.hasRniSupport = true
*.gnb.cellularNic.hasRniSupport = true
*.gnb.hasE2Support = true

# UE (necessário só para Style 2 — per-UE; sem isso hasUeCollector()
# nunca encontra nenhum UE, e Style 2 aceita a subscrição mas nunca
# tem dado nenhum para reportar)
*.ue[*].hasRniSupport = true
*.ue[*].cellularNic.hasRniSupport = true
```

Sem o par completo do lado do UE, o submódulo `nrUeCollector` (`NrUe.ned`,
condicional `if hasRniSupport`) nem chega a existir, e sem o flag de NIC, o
`packetFlowObserver` que o `UeStatsCollector` depende também não existe (erro
de NED "module not found" se só o nível de nó for setado).

### 2.4 Cenário de demonstração (`simulations/nr/e2demo/omnetpp.ini`)

`[Config E2Demo]`: 2 UEs, tráfego VoIP UL real (4 DRBs/QFIs por UE via
DSCP→QFI fallback do SDAP — mesma topologia de
`standalone_drb`/`VoIP-UL`), `sim-time-limit = 60s`,
`scheduler-class = "inet::RealTimeScheduler"` (obrigatório — sem ele o
`E2AgentApp` não consegue ter um socket SCTP real convivendo com o laço de
eventos). `[Config E2Demo_Heavy]` estende com um 3º UE e tráfego mais pesado.

`MacNodeId` dos UEs neste cenário = `nrMacNodeId`
(`NrUe.ned`: `2049 + índice sequencial`) → UE0=2049, UE1=2050 (UE2=2051 em
`E2Demo_Heavy`). É esse valor que se usa para endereçar um UE em uma
subscrição Style 2 ou numa RIC CONTROL.

`hasSdap=true` já está ligado nos dois lados (`*.gnb.cellularNic.hasSdap`,
`*.ue[*].cellularNic.hasSdap`), com `drbConfig` real: cada UE tem DRB0
(`qfiList=[1,2]`, default) e DRB1 (`qfiList=[3,4]`) — é de onde vem o QFI
reportado no Style 2 (§4.3): `getDefaultDrbQfi()` sempre retorna `1` pros dois
UEs neste cenário (primeiro QFI do DRB default).

`[Config E2Demo_RicManaged]` estende `E2Demo` só trocando a disciplina do
scheduler do gNB pra `RIC_MANAGED` (§2.6) — necessário pra uma RIC CONTROL
ter algum efeito real; `[Config E2Demo]` original continua em `QOS_PF`, sem
mudança nenhuma.

### 2.5 Múltiplos schedulers do gNB (`schedulingDisciplineDl`/`Ul`)

`LteMacEnb.ned` declara um scheduler por direção (DL/UL), escolhido por uma
string com `@enum(...)` próprio — **lista separada** do enum C++
`SchedDiscipline` (`LteCommonEnum.msg`), não sincronizada automaticamente
(achado ao vivo: um valor novo no enum C++ não passa a validação do NED até
entrar também nessa lista).

| Disciplina | Classe | Observação |
|---|---|---|
| `QOS_PF` | `QoSAwareScheduler` | proporcional-justo com peso de QoS por DRB (`drbQosConfig`) — usado por `[Config E2Demo]` |
| `RIC_MANAGED` | `RicManagedScheduler` | igual a `QOS_PF`, mais um teto por UE vindo de RIC CONTROL (§2.6) — usado por `[Config E2Demo_RicManaged]` |

### 2.6 RIC CONTROL: `RrmPolicy` e `RicManagedScheduler`

Uma RIC CONTROL Style 2/Action 6 aceita com sucesso grava uma `RrmPolicy`
(`stack/mac/RrmPolicy.h`) num mapa `map<MacNodeId, RrmPolicy>` dentro de
`LteMacEnbD2D` — chaveado por UE, não por DRB, porque é assim que a ação do
RIC endereça o alvo:

```cpp
struct RrmPolicy {
    int minPrbRatio = 0;        // aceito, NÃO aplicado
    int maxPrbRatio = 100;      // único campo realmente aplicado
    int dedicatedPrbRatio = 0;  // aceito, NÃO aplicado
};
```

Só `maxPrbRatio` tem efeito: **`RicManagedScheduler`** (subclasse de
`QoSAwareScheduler`, que continua **intocado** — restrição explícita do
projeto) faz a mesma alocação proporcional-justa da classe-mãe e, depois de
calcular a cota de bytes de cada UE por TTI, aplica um teto adicional se
aquele UE tiver uma `RrmPolicy` com `maxPrbRatio < 100`. `minPrbRatio`/
`dedicatedPrbRatio` ficam guardados mas sem efeito — garantir um mínimo/
reservado de verdade exigiria renormalizar a divisão entre os outros UEs
(mudança de algoritmo maior, não uma simples validação a mais).

**Sem efeito nenhum se o scheduler não for `RIC_MANAGED`** — `[Config
E2Demo]` (disciplina `QOS_PF`) recebe e reconhece a RIC CONTROL normalmente
(o `E2AgentApp` grava a política e responde Ack), mas nunca aplica nada,
porque `QoSAwareScheduler` nunca olha esse mapa.

---

## 3. Configuração do RIC (`oran-sc-ric`)

### 3.1 Localização e componentes

`$HOME/oran-sc-ric-simu5g/`, `docker-compose.yml` sobe:

| Serviço | Container | Papel |
|---|---|---|
| `e2term` | `ric_e2term` | termina E2AP/SCTP, porta `36421/sctp` publicada no host |
| `e2mgr` | `ric_e2mgr` | estado de conexão dos E2 Nodes |
| `submgr` | `ric_submgr` | gerencia subscrições E2SM-KPM (REST + E2AP) |
| `rtmgr_sim` | `ric_rtmgr_sim` | simula a tabela de rotas RMR |
| `appmgr` | `ric_appmgr` | gerência de xApps |
| `dbaas` | `ric_dbaas` | Redis, estado compartilhado |
| `python_xapp_runner` | `python_xapp_runner` | onde as xApps Python rodam (`kpm_mon_xapp.py`) |

### 3.2 Subir / derrubar

```sh
cd $HOME/oran-sc-ric-simu5g
docker compose up -d       # esperar ~20-30s antes do primeiro E2 Setup
docker compose down        # limpa tudo, inclusive o cooldown de gnbId (§3.3)
```

### 3.3 Comportamentos conhecidos (não são bugs do Simu5G)

- **Warm-up race:** logo após `docker compose up`, um E2 Setup pode suceder no
  E2AP mas a conexão cai de novo em ~2-3s. Só tentar de novo depois de
  aguardar o warm-up.
- **Cooldown de reconexão por `gnbId`:** o RIC impõe ~60s de espera antes de
  aceitar uma reconexão de um `gnbId` que acabou de se desconectar. Use um
  `gnbId` diferente a cada tentativa de teste na mesma sessão do RIC (override
  via linha de comando, §5).
- **Atraso variável entre aceite E2AP e entrega efetiva à xApp:** o
  `RIC-SUBSCRIPTION-REQUEST` é aceito rápido no nível E2AP (~2s de simulação),
  mas o registro da rota de entrega no `rtmgr_sim` (o que a xApp vê como
  "Successfully subscribed") pode demorar de forma bem variável — observado de
  ~14s até quase 1 minuto, pior sob duas xApps concorrentes. Indicações
  enviadas antes desse registro existir são perdidas. Ver
  `doc/fixes/2026-08-25-e2-full-scenario-live-validation.md` para a
  investigação completa. Mitigação: iniciar a(s) xApp(s) bem antes da
  simulação, ou usar `sim-time-limit` maior.

### 3.4 Patch obrigatório: bug de Aligned PER no `asn1tools`

A xApp de referência usa `asn1tools` (Python) para codificar
`RICactionDefinition`. A versão 0.167.0 tem um bug real: para `INTEGER` com
range > 65536 (`GranularityPeriod`, `GNB-CU-UE-F1AP-ID` — presentes em
**toda** subscrição, Style 1 e 2), o codec escreve o length-determinant errado
— inconsistente com o próprio código da biblioteca para `INTEGER`
irrestrito, e com qualquer decoder `asn1c` correto (incluindo o do
`E2AgentApp`). Sem o patch, **nenhuma subscrição real dessa xApp decodifica**.

Causa raiz completa, patch e histórico:
`test_ric/oran-sc-ric/xApps/python/patches/README.md` (mesmo repo do RIC).

**Reaplicar depois de todo `docker compose up`/`restart` do
`python_xapp_runner`** (não sobrevive — só existe na camada gravável do
container):

```sh
docker cp $HOME/.local/lib/python3.10/site-packages/asn1tools/codecs/per.py \
  python_xapp_runner:/usr/local/lib/python3.8/site-packages/asn1tools/codecs/per.py

# conferir (as duas devem imprimir 0.167.0)
python3 -c "import asn1tools; print(asn1tools.__version__)"
docker exec python_xapp_runner python3 -c "import asn1tools; print(asn1tools.__version__)"
```

### 3.5 RIC CONTROL da xApp de referência: dois bugs de terceiro, **ambos corrigidos** (2026-08-31)

`xApps/python/simple_rc_xapp.py`/`e2sm_rc_module.py` tinham dois problemas
reais e independentes na `RICcontrolRequest` de Style 2/Action 6 — nenhum dos
dois é código deste projeto, mas os dois bloqueavam qualquer teste real:

1. **Envelope E2AP montado na mão, byte a byte**
   (`_build_ric_control_request`), num esquema que não é PER de verdade
   (parece um TLV improvisado, com marcadores tipo BER — nunca decodificou em
   nenhum decoder ASN.1 correto). O comentário original dizia que era porque
   "`asn1tools` tem algum problema pra gerar `RIC-Control-Request`" —
   confirmado à exaustão: o parser do `asn1tools` genuinamente não suporta o
   idioma `Tipo{{ObjectSet}}` (X.681 Information Object Set) que o E2AP usa
   em toda mensagem (consertar isso de verdade exigiria implementar suporte a
   Information Object Class no `asn1tools`, fora de escopo).
2. **Payload E2SM-RC também incorreto** (`pack_ric_control_header_f1`/
   `pack_ric_control_msg`, via `asn1tools`) — achado só ao investigar o
   problema 1 a fundo. Uma suposição de sessão anterior era que esse lado "já
   funcionava" (usa `asn1tools` de verdade, não byte à mão); nunca tinha sido
   verificado de ponta a ponta. Decodificado isoladamente contra a gramática
   real: o header falha completamente, a mensagem "decodifica" mas produz
   uma estrutura de um item só, sem relação com a árvore `RRM-Policy`
   pretendida.

**Fix:** em vez de consertar os dois encoders Python (mesma classe de
problema do `asn1tools` com o E2AP, sem solução rápida),
`send_control_request_style_2_action_6` foi reescrita pra chamar um binário
C++ novo (`encode_style2_control_request_cli`) que reusa os encoders reais
já validados do `e2sim` (`rc_bridge_encode_control_request_style2` +
`generate_e2apv1_control_request_parameterized`, §4.6) — recebe só
`macNodeId`/`min`/`max`/`dedicatedPrbRatio` e devolve o PDU completo já
correto. `_build_ric_control_request` (só o envelope, via
`encode_control_request_cli`) continua sendo usada por
`send_control_request_style_3_action_1` (handover, Style 3/Action 1, fora do
escopo deste projeto — nunca testada). Detalhe completo, instruções de
build/deploy dos binários no container:
`xApps/python/patches/README.md` (seção "`e2sim_tools`", mesmo repo do RIC).

**Validado ao vivo, ponta a ponta**: `simple_rc_xapp.py` — praticamente
inalterada, só o encoder por baixo trocou — recebeu `RIC_CONTROL_ACK` do
`E2AgentApp` real 4 vezes seguidas (uma por cota de PRB do script de
exemplo). Guia de execução manual: §5.6.

---

## 4. Configuração da interface E2AP / E2SM-KPM

### 4.1 Versões e bibliotecas

- **E2AP:** v02.00, via `e2sim`
  (`$HOME/sim-e2-interface-oran/e2sim`, branch local
  `h-release-paper-sdap-fixes`, não publicada em nenhum origin remoto).
- **E2SM-KPM:** v4.00, unificado — Style 1 (antes em v01.02) e Style 2 foram
  migrados/implementados juntos sob o mesmo `e2sm-kpm-v4.00.asn` +
  `e2sm-v5.00.asn` (`E2SM-COMMON-IEs`), eliminando qualquer mistura de versão
  sob o mesmo `ranFunctionId`.
- **ASN1c usado:** fork `mouse07410/asn1c` (branch `vlm_master`), **não** o
  `asn1c` vanilla — o vanilla não suporta Aligned PER, só Unaligned. É o fork
  que o ecossistema O-RAN-SC de fato usa. Gerado com
  `asn1c -fcompound-names e2sm-kpm-v4.00.asn e2sm-v5.00.asn`. Esse fork torna
  ponteiro todo campo de tipo composto (mesmo obrigatório) — diferente do
  vanilla, importante saber se algum dia for regenerar a árvore.
- **`kpm_bridge`** (`e2sim/e2sm_examples/kpm_e2sm/bridge/kpm_bridge.{h,cpp}`):
  interface C, livre de ASN.1, entre `E2AgentApp.cc` e o encoder/decoder
  ASN.1c do `kpm_e2sm` — existe para que os dois conjuntos de tipos ASN.1
  vendorizados (E2AP no `e2sim` principal, E2SM-KPM no `kpm_e2sm`) nunca
  apareçam na mesma translation unit.

### 4.2 API do `kpm_bridge` (o que o `E2AgentApp.cc` de fato chama)

```c
long kpm_bridge_ran_function_description(uint8_t **out_buf);
// RAN Function Description anunciada no E2 Setup — declara Style 1 e 2.

long kpm_bridge_indication_header(const char *sender_name, uint8_t **out_buf);
// Header v4.00: só timestamp/metadata, sem cell/gNB id (isso já está no
// nível E2AP).

long kpm_bridge_style1_message(long dl_prb_usage, long ul_prb_usage, uint8_t **out_buf);
// Indication Message Style 1 (Format1): PRB usage agregado da célula.

long kpm_bridge_style2_message(long dl_delay_ms, long ul_delay_ms,
                                long dl_pdr_ppm, long ul_pdr_ppm, long qfi,
                                uint8_t **out_buf);
// Indication Message Style 2 (Format1): delay/PDR não-GBR + QFI de um UE.

int kpm_bridge_decode_action_definition(const uint8_t *buf, long len, long *mac_node_id_out);
// Decodifica a RICactionDefinition de uma subscrição: retorna 1 (Style 1),
// 2 (Style 2, com *mac_node_id_out setado), ou 0 (não suportado/rejeitar).

long kpm_bridge_encode_action_definition_style2(long mac_node_id, uint8_t **out_buf);
// Mirror do decoder acima -- lado RIC/xApp: monta uma ActionDefinition-
// Format2 (Style 2) pra assinar um UE. Usado por qos_scheduler_xapp (§5.7).

int kpm_bridge_decode_style2_message(const uint8_t *buf, long len,
                                      long *dl_delay_ms_out, long *ul_delay_ms_out,
                                      long *dl_pdr_ppm_out, long *ul_pdr_ppm_out,
                                      long *qfi_out);
// Mirror de kpm_bridge_style2_message -- lado RIC/xApp: decodifica uma
// indicação Style 2 recebida de volta nos 5 valores.
```

Toda função de encode retorna o tamanho codificado (Aligned PER) via
`*out_buf` (caller dá `free()`), ou `-1` em falha.

### 4.3 Estilos suportados e nomes de métrica

| Style | O que é | RAN Function ID | Métricas (nomes usados nas subscrições) |
|---|---|---|---|
| 1 | PRB usage da célula (agregado) | 2 | `RRU.PrbUsedDl`, `RRU.PrbUsedUl` |
| 2 | Delay/PDR não-GBR + QFI por UE | 2 | `SIMU5G.NonGbrDelayDl`, `SIMU5G.NonGbrDelayUl`, `SIMU5G.NonGbrPdrDl`, `SIMU5G.NonGbrPdrUl`, `SIMU5G.Qfi` |

Os nomes `SIMU5G.*` são convenção própria do projeto (vendor-specific), não
nomes O-RAN padronizados — documentados como tal no encoder. **"PDR" aqui é
taxa de descarte, não de entrega** — apesar do nome sugerir o oposto (Packet
Delivery Ratio), a fórmula real
(`BaseStationStatsCollector::add_dl_nongbr_pdr_cell_perUser`) é
`descartados / total`, então valor alto = pior, não melhor. `SIMU5G.Qfi` é o
QFI do DRB *default* do UE (§2.4) — `-1` se `hasSdap=false` ou sem DRB
default configurado; um UE pode ter QFIs espalhados por mais de um DRB, só o
primário é reportado (E2SM-KPM aqui só carrega inteiros escalares, não
listas).

### 4.4 Convenção de identidade de UE (Style 2)

UE é endereçado via `ueID.gNB-DU-UEID.gNB-CU-UE-F1AP-ID` — um `INTEGER` puro
(o `MacNodeId`/`nrMacNodeId` do Simu5G), **não** `gNB-UEID`
(que exigiria `amf-UE-NGAP-ID`/`GUAMI`, sem valor real já que o Simu5G não
modela AMF/NGAP). Escolhido por já ser exatamente o que a xApp de referência
usa (`e2sm_kpm_packer.py::_pack_ue_id_list`), sem precisar tocar a xApp.

### 4.5 Fluxo de subscrição no `E2AgentApp.cc`

`onSubscriptionRequest()` decodifica de verdade cada `ricActionDefinition`
(via `kpm_bridge_decode_action_definition`) — rejeita ações que não
decodificam. Suporta múltiplas subscrições concorrentes
(`std::vector<Subscription>`, cada uma com `{ricActionId, style, macNodeId}`).
Um único `reportTimer_` compartilhado dispara `sendIndications()` a cada
`reportingPeriod`, que itera todas as subscrições ativas e despacha por
style (`sendStyle1Indication`/`sendStyle2Indication`).

### 4.6 E2SM-RC (RIC CONTROL) — Style 2/Action 6

**Versão e biblioteca:** E2SM-RC (sem número de versão no nome do RAN
Function, mas gerado do `e2sm-rc-v5.00.asn` + `e2sm-v5.00.asn`, os mesmos
`.asn` já usados pro KPM v4.00). `rc_bridge`
(`e2sim/e2sm_examples/rc_e2sm/bridge/rc_bridge.{h,cpp}`) segue exatamente o
mesmo padrão do `kpm_bridge` (§4.1): translation unit isolada, visibilidade
oculta, 3 símbolos exportados (`nm -D --defined-only libe2sim_rc.so`
confirma).

**RAN Function ID = 3** (fixo, mesmo valor que a xApp de referência
`e2sm_rc_module.py` já hardcoda). Registrado junto do RAN Function 2 (KPM) na
mesma sessão E2AP — o `e2sim` já suporta múltiplas RAN Functions por
`func_id` nativamente (mapas internos em `E2Sim`), não precisou de mudança
nisso.

**Escopo deliberadamente estreito:** só **Style 2, Action 6** ("RRM Policy
Ratio" — quota de PRB por UE) é suportado. Handover (Style 3/Action 1) foi
descartado do escopo por decisão do usuário — é mobilidade, não gestão de
recurso. O decoder (`rc_bridge_decode_control_request`) é específico pra
essa árvore exata de `RANParameter`, não um decoder genérico de E2SM-RC —
mesmo padrão pragmático do `kpm_bridge_decode_action_definition`.

**API do `rc_bridge`:**

```c
long rc_bridge_ran_function_description(uint8_t **out_buf);
// RAN Function Description anunciada no E2 Setup — declara só Style 2/Action 6.

int rc_bridge_decode_control_request(const uint8_t *header_buf, long header_len,
                                      const uint8_t *message_buf, long message_len,
                                      long *mac_node_id_out,
                                      int *min_prb_ratio_out, int *max_prb_ratio_out,
                                      int *dedicated_prb_ratio_out);
// Decodifica ricControlHeader (Format1: ueID + style + action) e
// ricControlMessage (Format1: árvore RANParameter com os 3 ratios).
// Retorna 1 em sucesso, 0 se não for Style 2/Action 6 ou não decodificar.

int rc_bridge_encode_control_request_style2(long mac_node_id, int min_prb_ratio,
                                             int max_prb_ratio, int dedicated_prb_ratio,
                                             uint8_t **header_buf_out, long *header_len_out,
                                             uint8_t **message_buf_out, long *message_len_out);
// Mirror do decoder acima -- lado RIC/xApp: monta ricControlHeader +
// ricControlMessage pra um cliente mandar de verdade. Usado por
// qos_scheduler_xapp, encode_style2_control_request_cli (§3.5) e pelo
// harness fake_ric_control_client.
```

**Convenção de UE ID** — igual ao Style 2 do KPM (§4.4):
`ueID.gNB-DU-UEID.gNB-CU-UE-F1AP-ID` = `MacNodeId`.

**Árvore `RANParameter` da Action 6** (o que `send_control_request_style_2_
action_6` da xApp de referência manda, e o que o decoder espera): IDs
aninhados `1`(List)→`2`(Struct)→`3`(Struct)→`5`(List)→`6`(Struct)→
`7`(PLMN)/`8`(S-NSSAI, com `9`/`10` dentro), com `11`=Min, `12`=Max,
`13`=Dedicated PRB Ratio como irmãos de `5` dentro do Struct `3`. Os
valores escalares usam o braço `ranP-Choice-ElementFalse` (não
`ElementTrue`) — achado só ao testar contra a árvore real da xApp, os dois
braços têm exatamente a mesma forma (`{ranParameter_value}` opcional), o
nome do braço não é um booleano sobre o valor em si.

**Fluxo no `E2AgentApp.cc`:** `onControlRequest()` extrai `RICrequestID` +
`ricControlHeader`/`ricControlMessage` (octet strings) da
`RICcontrolRequest`, chama `rc_bridge_decode_control_request`, e em sucesso
grava a política (`mac_->setRrmPolicy(...)`, §2.6) e responde
`RICcontrolAcknowledge`; em falha, responde `RICcontrolFailure` com
`Cause_PR_ricRequest`/`CauseRICrequest_control_message_invalid`. Nunca
crasha em entrada malformada — `e2ap_handle_sctp_data` (no `e2sim`) checa o
resultado do `asn_decode()` antes de despachar qualquer coisa (achado ao
vivo: antes desse fix, um PDU malformado — como o do §3.5, antes do fix —
chegava a despachar um `RANfunctionID` sentinela inválido, que crashava o
`aper_encode` na resposta).

**Do outro lado (montar uma `RICcontrolRequest` de verdade, papel de
RIC/xApp):** não é responsabilidade do `rc_bridge` (que só sabe E2SM-RC) —
o envelope E2AP é montado por `encoding::generate_e2apv1_control_request_
parameterized` (`e2sim/src/encoding/encode_e2apv1.{cpp,hpp}`, árvore ASN.1
principal do `e2sim`, separada da do `rc_e2sm`). Monta `RICrequestID`/
`RANfunctionID`/`RICcontrolHeader`/`RICcontrolMessage` e a IE opcional
`RICcontrolAckRequest`. É esse par (`rc_bridge_encode_control_request_
style2` + `generate_e2apv1_control_request_parameterized`) que
`qos_scheduler_xapp`, `fake_ric_control_client` e
`encode_style2_control_request_cli` (§3.5) usam.

---

## 5. Guia de execução manual (passo a passo)

### 5.1 Subir o RIC e preparar o ambiente

```sh
cd $HOME/oran-sc-ric-simu5g
docker compose up -d
# aguardar ~20-30s de warm-up (§3.3)

docker cp $HOME/.local/lib/python3.10/site-packages/asn1tools/codecs/per.py \
  python_xapp_runner:/usr/local/lib/python3.8/site-packages/asn1tools/codecs/per.py
```

### 5.2 Iniciar a(s) xApp(s) — antes da simulação, com `-u` (unbuffered)

```sh
# Style 1
docker compose -f $HOME/oran-sc-ric-simu5g/docker-compose.yml \
  exec python_xapp_runner python3 -u /opt/xApps/kpm_mon_xapp.py \
  --e2_node_id gnb_001_001_000000<XX> --ran_func_id 2 \
  --kpm_report_style 1 --metrics RRU.PrbUsedDl,RRU.PrbUsedUl

# Style 2 (portas diferentes se for rodar concorrente ao Style 1;
# <MacNodeId> = 2049 ou 2050 em [Config E2Demo], ver §2.4)
docker compose -f $HOME/oran-sc-ric-simu5g/docker-compose.yml \
  exec python_xapp_runner python3 -u /opt/xApps/kpm_mon_xapp.py \
  --http_server_port 8093 --rmr_port 4563 \
  --e2_node_id gnb_001_001_000000<XX> --ran_func_id 2 \
  --kpm_report_style 2 --ue_ids <MacNodeId> \
  --metrics SIMU5G.NonGbrDelayDl,SIMU5G.NonGbrDelayUl,SIMU5G.NonGbrPdrDl,SIMU5G.NonGbrPdrUl
```

`<XX>` = os últimos 2 hex chars do `gnbId` que a simulação vai usar (§5.3) —
`e2_node_id` é sempre `gnb_001_001_000000<gnbId hex>`. **Sem `-u`, o stdout do
Python fica em buffer de bloco** quando redirecionado para arquivo/pipe — o
processo pode parecer travado sem ter travado de verdade.

### 5.3 Rodar a simulação — dentro do shell do `opp_env`, com `gnbId` novo

```sh
cd $HOME/Simu5G-oran/simulations/nr/e2demo
opp_env run -w $HOME/Documentos/omnet_simu_1.6.0 -c '
  cd $HOME/Simu5G-oran/simulations/nr/e2demo
  opp_run -u Cmdenv -n .:../../../src:../..:$INET_ROOT/src \
    -l ../../../src/simu5g -l $INET_ROOT/src/INET \
    --*.gnb.e2agent.gnbId="\"000000<XX>\"" \
    -c E2Demo omnetpp.ini
'
```

Notas:
- `-n` precisa das 4 raízes NED juntas (`.`, `../../../src`, `../..`,
  `$INET_ROOT/src`) — sem `../..` a network `SingleCell_Standalone` não
  resolve.
- **Sempre use caminho absoluto no `cd` dentro do `-c`** — o script herda o
  cwd de quem chamou `opp_env run`, não faz `cd` automático pro `-w`.
- Override de parâmetro string no `omnetpp.ini` via linha de comando precisa
  de aspas duplas escapadas (é `string` no NED):
  `--*.gnb.e2agent.gnbId="\"000000XX\""`.
- Use um `<XX>` **novo a cada tentativa** na mesma sessão do RIC (§3.3).

### 5.4 Validar

Na saída da xApp, confirmar que os valores recebidos variam com o tempo e
fazem sentido pro tráfego real do cenário (não são os fixos do harness de
teste, `37`/`21` para Style 1 ou `12`/`8`/`500`/`300` para Style 2).

### 5.5 Problemas comuns

| Sintoma | Causa | Solução |
|---|---|---|
| `OSError: Address already in use` | processo Python anterior ainda vivo no container (parada do wrapper não mata o processo dentro) | `docker compose restart python_xapp_runner` (reaplicar o patch do `asn1tools` depois — geralmente sobrevive a `restart`, não a `down`+`up`) |
| Setup sucede mas conexão cai em 2-3s | warm-up race do RIC recém-subido | esperar mais, tentar de novo |
| `scheduleAt(): ... currently scheduled` | bug já corrigido (§6) — se reaparecer, é regressão | conferir o fix em `E2AgentApp.cc::onSubscriptionRequest` |
| Style 2 aceita mas nunca tem dado | `hasRniSupport` faltando do lado do UE (§2.3) | conferir as duas linhas no `[Config E2Demo]` |
| Nada chega em nenhuma xApp mesmo com Setup+Subscription ok | atraso de entrega do RIC (§3.3), não é bug do Simu5G | iniciar a xApp bem antes da simulação; conferir logs do Simu5G (`[E2AP ASN] Encoded succesfully`) pra confirmar que o lado Simu5G está mandando |
| `Address already in use` na porta HTTP/RMR da xApp de RIC CONTROL, mesmo já tendo feito `restart` uma vez | processo anterior (ex. um `timeout N` que matou o wrapper mas não o processo dentro do container) ainda preso — mais comum em ciclos rápidos de tentativa | `docker compose restart python_xapp_runner` de novo (o `e2sim_tools` do §3.5/§5.6 sobrevive a `restart`, só não a `down`+`up`) |

### 5.6 Guia de execução manual — RIC CONTROL (E2SM-RC Style 2/Action 6) contra o `oran-sc-ric` real

Desde 2026-08-31 (§3.5) a xApp de referência funciona de verdade — só
precisa dos binários `e2sim_tools` deployados no container antes.

**Passo 0 — build + deploy dos binários (uma vez por recriação do stack, não
sobrevive a `down`/`up`, igual ao patch do `asn1tools`):**

```sh
E2SIM=$HOME/sim-e2-interface-oran/e2sim
cd $E2SIM/e2sm_examples/rc_e2sm/bridge/test

g++ -std=c++17 -D ASN_DISABLE_OER_SUPPORT -static-libgcc -static-libstdc++ \
  -o encode_style2_control_request_cli encode_style2_control_request_cli.cpp \
  -I$E2SIM/src/base -I$E2SIM/src/encoding -I$E2SIM/src/SCTP -I$E2SIM/src/DEF \
  -I$E2SIM/src/messagerouting -I$E2SIM/src/ASN1c -I$E2SIM/e2sm_examples/rc_e2sm/bridge \
  -L$E2SIM/build -L$E2SIM/e2sm_examples/rc_e2sm/bridge/build -le2sim_shared -le2sim_rc

docker exec python_xapp_runner mkdir -p /opt/e2sim_tools
docker cp encode_style2_control_request_cli python_xapp_runner:/opt/e2sim_tools/
docker cp $E2SIM/build/libe2sim_shared.so python_xapp_runner:/opt/e2sim_tools/
docker cp $E2SIM/e2sm_examples/rc_e2sm/bridge/build/libe2sim_rc.so python_xapp_runner:/opt/e2sim_tools/
```

(instruções completas, inclusive o segundo binário `encode_control_request_cli`
usado pelo handover não-testado, em
`test_ric/oran-sc-ric/xApps/python/patches/README.md`, seção "`e2sim_tools`")

**Passo 1 — subir o RIC e rodar a simulação** (igual §5.1/§5.3, mas
`[Config E2Demo_RicManaged]` — precisa do scheduler `RIC_MANAGED` pra ter
efeito real, §2.5):

```sh
cd $HOME/Simu5G-oran/simulations/nr/e2demo
opp_env run -w $HOME/Documentos/omnet_simu_1.6.0 -c '
  cd $HOME/Simu5G-oran/simulations/nr/e2demo
  opp_run -u Cmdenv -n .:../../../src:../..:$INET_ROOT/src \
    -l ../../../src/simu5g -l $INET_ROOT/src/INET \
    --*.gnb.e2agent.gnbId="\"000000<XX>\"" \
    -c E2Demo_RicManaged omnetpp.ini
'
```

**Passo 2 — disparar o RIC CONTROL** (de outro terminal, `<MacNodeId>` =
2049 ou 2050):

```sh
docker compose -f $HOME/oran-sc-ric-simu5g/docker-compose.yml \
  exec python_xapp_runner python3 -u /opt/xApps/simple_rc_xapp.py \
  --e2_node_id gnb_001_001_000000<XX> --ran_func_id 3 \
  --gnb_cu_ue_f1ap_id <MacNodeId>
```

Esperado: `Received RIC_CONTROL_ACK` a cada 5s, uma vez por cota de PRB do
script de exemplo (10/30, 10/50, 10/70, 10/100, em loop). Confirmar o efeito
real comparando `RRU.PrbUsedUl`/`Dl` (Style 1, §5.2) do UE controlado contra
o outro UE (sem política).

**Validar só o decode, sem RIC/rede (opcional, mais rápido pra iterar numa
mudança no `rc_bridge`):**

```sh
E2SIM=$HOME/sim-e2-interface-oran/e2sim
cmake -S $E2SIM/e2sm_examples/rc_e2sm/bridge -B $E2SIM/e2sm_examples/rc_e2sm/bridge/build \
  && cmake --build $E2SIM/e2sm_examples/rc_e2sm/bridge/build -j$(nproc)

cd $E2SIM/e2sm_examples/rc_e2sm/bridge/test
mkdir -p objs
for f in $E2SIM/e2sm_examples/rc_e2sm/src/ASN1c/*.c; do
  gcc -c -O0 -std=c11 -I$E2SIM/e2sm_examples/rc_e2sm/src/ASN1c -o "objs/$(basename "$f" .c).o" "$f"
done
g++ -std=c++17 -O0 -o test_rc_roundtrip test_rc_roundtrip.cpp ../rc_bridge.cpp objs/*.o \
  -I$E2SIM/e2sm_examples/rc_e2sm/src/ASN1c -I$E2SIM/e2sm_examples/rc_e2sm/bridge
./test_rc_roundtrip
# esperado: "[test] PASS" com macNodeId/min/max/dedicated batendo
```

Detalhe completo (por que essa forma de build, o bug de encoder do `asn1c`
achado no caminho): `rc_e2sm/bridge/test/README.md`.

### 5.7 Guia de execução manual — harness/xApp C++ próprio (sem o RIC docker)

Alternativa mais rápida de iterar em mudanças no `E2AgentApp`, sem precisar
subir a stack docker inteira nem lidar com o warm-up/cooldown do RIC de
teste (§3.3). Dois binários no mesmo diretório
(`e2sim/e2sm_examples/rc_e2sm/bridge/test/`), cada um fazendo o papel de RIC
(servidor SCTP) sozinho — só rodar e apontar a simulação pra ele, sem docker
nenhum:

```sh
E2SIM=$HOME/sim-e2-interface-oran/e2sim

# build (uma vez): libe2sim_shared (já buildada em §2.1), libe2sim_rc e
# libe2sim_kpm (mesmo padrão CMake de §4.1/§4.6)

# fake_ric_control_client: só Setup + um RIC CONTROL fixo, valida a mecânica
cd $E2SIM/e2sm_examples/rc_e2sm/bridge/test
g++ -std=c++17 -D ASN_DISABLE_OER_SUPPORT -o fake_ric_control_client fake_ric_control_client.cpp \
  -I$E2SIM/src/base -I$E2SIM/src/encoding -I$E2SIM/src/SCTP -I$E2SIM/src/DEF \
  -I$E2SIM/src/messagerouting -I$E2SIM/src/ASN1c -I$E2SIM/e2sm_examples/rc_e2sm/bridge \
  -L$E2SIM/build -Wl,-rpath,$E2SIM/build \
  -L$E2SIM/e2sm_examples/rc_e2sm/bridge/build -Wl,-rpath,$E2SIM/e2sm_examples/rc_e2sm/bridge/build \
  -le2sim_shared -le2sim_rc

# qos_scheduler_xapp: xApp única de verdade -- assina Style 2, decide uma
# política simples com base em latência+PDR reais, manda RIC CONTROL
g++ -std=c++17 -D ASN_DISABLE_OER_SUPPORT -o qos_scheduler_xapp qos_scheduler_xapp.cpp \
  -I$E2SIM/src/base -I$E2SIM/src/encoding -I$E2SIM/src/SCTP -I$E2SIM/src/DEF \
  -I$E2SIM/src/messagerouting -I$E2SIM/src/ASN1c \
  -I$E2SIM/e2sm_examples/rc_e2sm/bridge -I$E2SIM/e2sm_examples/kpm_e2sm/bridge \
  -L$E2SIM/build -Wl,-rpath,$E2SIM/build \
  -L$E2SIM/e2sm_examples/rc_e2sm/bridge/build -Wl,-rpath,$E2SIM/e2sm_examples/rc_e2sm/bridge/build \
  -L$E2SIM/e2sm_examples/kpm_e2sm/bridge/build -Wl,-rpath,$E2SIM/e2sm_examples/kpm_e2sm/bridge/build \
  -le2sim_shared -le2sim_rc -le2sim_kpm

# rodar (aceita e2agent.ricAddress/ricPort default 127.0.0.1:36421, sem mudar nada no .ini)
./qos_scheduler_xapp 127.0.0.1 36421 2049 60 &   # macNodeId=2049, até 60 indicações

cd $HOME/Simu5G-oran/simulations/nr/e2demo
opp_env run -w $HOME/Documentos/omnet_simu_1.6.0 -c '
  cd $HOME/Simu5G-oran/simulations/nr/e2demo
  opp_run -u Cmdenv -n .:../../../src:../..:$INET_ROOT/src \
    -l ../../../src/simu5g -l $INET_ROOT/src/INET \
    -c E2Demo_RicManaged omnetpp.ini
'
```

Sem cooldown de `gnbId` (nada guarda estado entre execuções, ao contrário do
`oran-sc-ric`) — pode reusar o `gnbId` default do `.ini` à vontade. A
política de decisão de `qos_scheduler_xapp` é deliberadamente simples
(`maxPrbRatio` cai conforme delay/PDR pioram, `[10,100]`) — ver
`Simu5G/doc/fixes/2026-08-31-qos-scheduler-xapp.md` pro achado de que essa
política, sem histerese, pode causar congestionamento real e crescente
depois de bater no piso (não é bug, é a política sendo agressiva demais —
ponto de ajuste, não corrigido).

---

## 6. O que foi alterado, incluído e por quê

Resumo executivo, mais recente primeiro. Detalhe completo (trechos de
código, logs de validação) em cada link.

### 6.1 Split real de métricas GBR/non-GBR nos stats collectors (2026-09-14)

Os getters GBR (`get_{dl,ul}_gbr_*_ue()`, `get_{dl,ul}_gbr_*_cell()`) eram
stubs hardcoded retornando `-1` — e pior, os getters "non-GBR" usados hoje
pelo `E2AgentApp` (Style 2) e pelo RNI Service na verdade misturavam **todo**
o tráfego de um UE/célula, independente do `DrbQosEntry::gbr` configurado por
DRB (`drbQosConfig`, §2.2). Bloqueava o próximo passo do projeto (dataset de
treino de RRM via DRL, §6.4): o modelo precisa distinguir QoS de fluxos GBR e
non-GBR, mas o simulador era estruturalmente cego a essa distinção nos
números que produzia.

Implementado em 5 categorias (`PacketFlowObserverEnb`/`Ue`, `UeStatsCollector`,
`BaseStationStatsCollector`, `LteMacEnb`, `LteSchedulerEnb`) — delay/PDR/
throughput/volume por UE em DL+UL, contagem de UEs ativas por célula, PDR por
célula, e uso de PRB por célula (o mais caro, único que toca o hot path do
scheduler). A infraestrutura de rastreamento por `DrbKey` (UE+DRB) já existia
em todas as camadas certas — o trabalho foi overwhelmingly re-chaveamento de
agregação (`MacNodeId` → `(MacNodeId, gbr)`), não tracking novo. Sentinela
`-1` mantido, mas agora significa "UE/célula sem nenhum DRB desse tipo
configurado" (não "sem tráfego na janela", que continua `0`) — 100%
retrocompatível com cenários que nunca configuram `drbQosConfig`.

Dois bugs reais de ordem de inicialização encontrados e corrigidos durante a
validação ao vivo (nenhum dos dois existia antes, porque nada antes deste
fix desreferenciava `mac_`/`packetFlowObserver_` durante a fase de
inicialização): `BaseStationStatsCollector::addUeCollector()` é chamado a
partir de `LteMacUe::initialize()` (`INITSTAGE_NETWORK_LAYER`), antes do
próprio `mac_` do `BaseStationStatsCollector` ser vinculado
(`INITSTAGE_APPLICATION_LAYER`); e mesmo adiando, `UeStatsCollector::
packetFlowObserver_` do lado UE vincula no **mesmo estágio nomeado**, sem
ordem relativa garantida entre módulos. Corrigido com dois passes de
"catch-up" (`INITSTAGE_APPLICATION_LAYER` e `INITSTAGE_LAST`, este último
estritamente depois de todo módulo da rede).

Config de cenário ajustada: `[Config E2Demo]`/`[Config E2Demo_Heavy]`/
`[Config Standalone]` tinham **todo** DRB marcado `gbr:true` — mudado pra
DRB 0 continuar GBR e DRB 1 virar non-GBR, por UE, pra ter mix real. Validado
ao vivo (`opp_run`, sem RIC): split de delay em UL confirmado divergindo de
verdade entre os dois buckets (não é um artefato). **Fora de escopo**: o
`E2AgentApp`/`kpm_bridge` ainda não expõem os novos getters GBR via E2SM-KPM
(ver §6.11) — isso é o próximo passo pro dataset de RRM via DRL conseguir
ler GBR pelo caminho do RIC. Detalhe completo:
[2026-09-14-gbr-nongbr-stats-split.md](fixes/2026-09-14-gbr-nongbr-stats-split.md).

### 6.2 RIC CONTROL contra o `oran-sc-ric` real: dois bugs de terceiro corrigidos (2026-08-31)

Fecha de vez o que a Fase 4 do RIC CONTROL (§6.3) tinha deixado como
"bloqueado por bug de terceiro": a xApp de referência (`simple_rc_xapp.py`)
tinha **dois** bugs reais e independentes, não um só — o envelope E2AP
hand-rolled já documentado, e (achado só ao investigar o primeiro a fundo,
usando um trecho do encoder real do FlexRIC como referência) o **payload
E2SM-RC** também estava incorreto (`pack_ric_control_header_f1`/
`pack_ric_control_msg`, via `asn1tools` — nunca verificado de ponta a ponta
antes, uma suposição de sessão anterior que se provou errada ao decodificar
os bytes reais isoladamente). Fix: dois binários C++ novos
(`encode_control_request_cli`, `encode_style2_control_request_cli`) que a
xApp Python passa a chamar via `subprocess`, reusando os encoders já
validados do `e2sim` em vez de tentar consertar os dois encoders Python (a
mesma classe de limitação do `asn1tools` com o E2AP, sem solução rápida).
Validado ao vivo: `simple_rc_xapp.py`, praticamente inalterada, recebeu
`RIC_CONTROL_ACK` do `E2AgentApp` real 4 vezes seguidas. Commits: `e2sim`
`3ab7bf4`, `oran-sc-ric` `da87979`. Detalhe completo: §3.5/§5.6 acima e
[2026-08-31-e2-ric-control-request-encoder.md](fixes/2026-08-31-e2-ric-control-request-encoder.md)
(seção 5).

### 6.3 Encoder C++ de `RICcontrolRequest` — Fase 4 do RIC CONTROL fechada via harness próprio (2026-08-31)

Antes do fix acima, a Fase 4 (validação de ponta a ponta do RIC CONTROL) foi
fechada com um harness C++ próprio (`fake_ric_control_client`) fazendo o
papel de RIC — sem precisar consertar a xApp Python ainda. Duas peças novas
no `e2sim`: `generate_e2apv1_control_request_parameterized`
(`encode_e2apv1.cpp`, envelope E2AP — mirror de `generate_e2apv1_control_
acknowledge` já existente) e `rc_bridge_encode_control_request_style2`
(par simétrico de `rc_bridge_decode_control_request`, §4.6). Antes de
implementar isso, a via "consertar a xApp Python usando `asn1tools`" foi
investigada e descartada: o `asn1tools` genuinamente não suporta o idioma
`Tipo{{ObjectSet}}` (X.681 Information Object Set) que o E2AP usa em toda
mensagem — confirmado isolando a causa exata no parser (`parser.py`), que
extrai só o caractere `{` solto em vez do nome do object set; consertar
isso de verdade exigiria implementar table constraints também, fora de
escopo. No caminho, dois bugs reais pré-existentes no `e2sim` (nunca
exercitados porque nada usava o lado servidor SCTP dele antes) foram
achados e corrigidos: `accept()` com `addrlen` não inicializado, e tamanhos
errados de `BIT STRING`/`OCTET STRING` em `generate_e2apv1_setup_response`
(nunca tinha um chamador real). Validado ao vivo contra o `E2AgentApp`
real. Commits: `e2sim` `00c4ebf`, `45bf671`, `1008d1a`, `26e7004`, `b838e1f`.
Detalhe completo: [2026-08-31-e2-ric-control-request-encoder.md](fixes/2026-08-31-e2-ric-control-request-encoder.md).

### 6.4 xApp única de ponta a ponta: latência+PDR+QFI → decisão → RIC CONTROL (2026-08-31)

Pedido do usuário: simular um cenário de ponta a ponta com uma xApp
gerindo o scheduler com base em dados reais. Escopo acordado (QoS/CQI/
jitter tinham custo de implementação bem diferente entre si, ver §6.11):
**latência + PDR (não-GBR) + QFI**. QFI exigiu expor `NrSdap`/`DrbTable`
pro `E2AgentApp` (§2.2, `sdapModule`) e um novo `SIMU5G.Qfi` no E2SM-KPM
Style 2 (§4.3) — GBR real ficou de fora porque não existia como dado real no
Simu5G (`get_{dl,ul}_gbr_pdr_ue()` sempre `-1`, stub nunca implementado; **isso
mudou em 2026-09-14, ver §6.1** — os stats collectors agora têm split real de
GBR/non-GBR, mas o `E2AgentApp`/`kpm_bridge` ainda não expõem os novos
getters GBR via E2SM-KPM).
`qos_scheduler_xapp` (novo, §5.7) fecha o laço: assina Style 2, decodifica
cada indicação real, calcula uma política simples (`maxPrbRatio` cai
conforme delay/PDR pioram) e manda via RIC CONTROL quando muda o
suficiente. Validado ao vivo: 59 indicações reais processadas, política
aplicada e reconhecida (Ack). Achado colateral honesto, não corrigido: a
política, sem histerese, causou congestionamento real e crescente depois
de bater no piso de `maxPrbRatio` — documentado como limitação conhecida da
política ilustrativa, não um bug do encanamento E2. Também validado
Style 2 (com QFI) contra o `oran-sc-ric` real com a xApp de referência de
terceiro (decoder independente, não escrito por este projeto). Commits:
Simu5G `6945a6bf`+doc; `e2sim` `f87c2d2`, `76df031`, `8a3c7ee`. Detalhe
completo: [2026-08-31-qos-scheduler-xapp.md](fixes/2026-08-31-qos-scheduler-xapp.md).

### 6.5 RIC CONTROL: E2SM-RC Style 2/Action 6 (2026-08-25)

Fechado o ciclo Report→Control: o `E2AgentApp` agora também aceita
`RICcontrolRequest` (RAN Function 3, E2SM-RC), decodifica uma quota de PRB
por UE (Style 2/Action 6: `min`/`max`/`dedicated_prb_ratio`) e aplica o
`max_prb_ratio` de verdade via um scheduler novo e separado,
`RicManagedScheduler` — `QoSAwareScheduler` (usado por `[Config E2Demo]`)
**não foi alterado**, por restrição explícita do projeto. Handover (Style
3/Action 1) ficou fora do escopo — o projeto trabalha só com gestão de
recurso (QoS/PRB), não mobilidade.

No caminho, 3 bugs reais de robustez foram encontrados e corrigidos no
`e2sim` (RICcontrol nunca tinha um usuário real antes: `asn_decode()` sem
checar `rval.code`, sentinela `-1` de RANfunctionID alimentando um encode
inválido) e no Simu5G (`LteMacEnbD2D::getRrmPolicyMap()` retornando
`nullptr` enquanto vazio — cacheado permanentemente pelo scheduler, que é
construído antes do `E2AgentApp` popular o mapa). Validado ao vivo numa
simulação real (UE com `maxPrbRatio=10%` teve sua cota cortada de 6627B pra
662B por TTI, o outro UE ficou intocado) e via um harness de round-trip
local (decode isolado, sem RIC). A xApp de referência de teste
(`simple_rc_xapp.py`) está com um bug de terceiro — monta o envelope E2AP à
mão e produz bytes inválidos — não corrigida, contornada pelas duas
validações acima (§3.5, §5.6). Detalhe completo:
[2026-08-25-e2-ric-control.md](fixes/2026-08-25-e2-ric-control.md).

### 6.6 Correções desta sessão (2026-08-25) — primeira validação E2E real

Todo o trabalho anterior tinha sido validado em duas metades separadas
(simulação completa sem subscrição real; harness fora do OMNeT++ com valores
fixos). Esta sessão rodou o `E2AgentApp` de verdade dentro da simulação, com
xApp real subscrevendo e tráfego real gerando os dados — e encontrou dois
bugs reais que impediam exatamente isso de funcionar:

- **`E2AgentApp.cc`: crash com subscrições concorrentes.**
  `onSubscriptionRequest()` reagendava o `reportTimer_` (compartilhado entre
  todas as subscrições) sem checar se já estava agendado — a segunda
  subscrição concorrente (Style 1 + Style 2 quase juntas, o uso normal, não
  um caso extremo) derrubava a simulação. **Por que usar o fix:** sem ele, o
  cenário mais comum de uso (mais de uma xApp observando o mesmo gNB) crasha
  sempre. Fix: só chama `scheduleAt()` se `!reportTimer_->isScheduled()`.
- **`[Config E2Demo]`: faltava `hasRniSupport` do lado do UE.** Style 2
  aceitava a subscrição normalmente mas nunca continha dado real — o
  submódulo coletor do UE nem existia. **Por que usar o fix:** é a única
  forma de Style 2 (per-UE) funcionar de verdade; sem ele a feature existe no
  código mas é inutilizável em qualquer cenário. Fix: as duas linhas de
  `hasRniSupport` (nó + NIC) em `[Config E2Demo]`.

Ambos validados ao vivo com dados reais e variáveis do tráfego (não fixos):
Style 1 PRB usage 0-14%, Style 2 delay UL não-GBR 18-20000. Investigado
também (não é bug de código, caracterizado e documentado) um atraso variável
de entrega sob subscrições concorrentes — ver §3.3.
Commits: `346938d4`, `3eb4a40c`. Detalhe completo:
[2026-08-25-e2-full-scenario-live-validation.md](fixes/2026-08-25-e2-full-scenario-live-validation.md).

### 6.7 Migração pra E2SM-KPM v4.00 + Style 2 (2026-08-24)

Style 1 vivia sob E2SM-KPM v01.02, que **não tem** `Format2` (endereçamento
por UE) em lugar nenhum — sem alternativa pra implementar Style 2 sem
misturar versões sob o mesmo `ranFunctionId` (risco não testado), o projeto
migrou tudo pra v4.00: árvore ASN1c regerada do fork `mouse07410/asn1c`,
`encode_kpm.{cpp,hpp}` e `kpm_bridge.{h,cpp}` reescritos, `E2AgentApp.{h,cc}`
portado pra decodificar `ricActionDefinition` de verdade e suportar múltiplas
subscrições. De caminho, dois bugs de terceiros foram achados e corrigidos:
crash no reject-path do `e2sim` (4 bugs na resposta de rejeição de
subscrição) e o bug de Aligned PER no `asn1tools` (§3.4). **Por que usar:**
sem isso, Style 2 simplesmente não existe, e a única forma de testar
subscrições reais (rejeitar as inválidas) crashava o processo assim que
exercitada pela primeira vez. Detalhe completo:
[2026-08-24-e2sm-kpm-v4-migration.md](fixes/2026-08-24-e2sm-kpm-v4-migration.md).

### 6.8 Alinhamento de versão E2SM-KPM v01.02 (2026-08-23)

A xApp de referência decodificava com um schema v4.00, mas o `E2AgentApp`
ainda codificava v01.02 — reconstruído o `.asn` v01.02 a partir dos headers C
(texto-fonte original nunca encontrado), verificado byte a byte. Superado
pela migração completa pra v4.00 (§6.7), mas documentado porque foi o passo
que primeiro validou indicações reais decodificadas pela xApp real. Detalhe:
[2026-08-23-e2sm-kpm-v0102-alignment.md](fixes/2026-08-23-e2sm-kpm-v0102-alignment.md).

### 6.9 Port original do E2 Agent (2026-08-23)

`E2AgentApp` adaptado (não copiado) de um projeto separado
(`paper_sdap/`, contra uma árvore antiga do Simu5G) pra v1.6.0 atual —
Style 1 apenas, validado ao vivo (59/59 indicações, sem gaps de sequência).
Dois bugs reais e independentes do E2 encontrados no caminho (PRB usage
sempre zerado): divisão por zero em
`LteSchedulerEnb::resourceBlockStatistics()` e truncamento prematuro em
`L2MeasBase::computeMean()`. **Por que usar:** sem esses dois fixes, PRB usage
reporta sempre 0 independente do E2 estar certo ou não — mascarava qualquer
outro teste. Detalhe: [2026-08-23-e2-ric-port.md](fixes/2026-08-23-e2-ric-port.md).

### 6.10 Fix de QFI no uplink do SDAP (2026-08-20)

Não é sobre o E2 diretamente, mas o cenário `E2Demo` reaproveita a mesma
topologia/config de DRB de `standalone_drb` — sem este fix, os QFIs de
uplink apareciam sempre zerados/errados nos logs (um bug de impressão que
escondia um segundo bug de propagação), o que teria inviabilizado usar esse
tráfego como fonte de dado real pro E2. Detalhe:
[2026-08-20-sdap-qfi-uplink-fix.md](fixes/2026-08-20-sdap-qfi-uplink-fix.md).

### 6.11 Deliberadamente fora de escopo (ainda não implementado)

- **CQI** — existe nativamente na camada MAC/AMC (`UserTxParams::cqiVector`),
  mas fora do `BaseStationStatsCollector`; precisaria de um caminho de dado
  novo (MAC → StatsCollector) além do formato E2SM-KPM novo.
- **Jitter** — só existe como métrica de aplicação hoje (`VoipReceiver`), não
  como métrica de camada RAN/L2 — expor via RIC seria decisão de modelagem
  nova, não encanamento.
- **Throughput por UE (Style 5)** — bloqueado por um bug real, não resolvido,
  do RLC oficial do Simu5G (`RlcUmRxEntityBase::handleBurst()`).
- **GBR via E2SM-KPM** — os stats collectors (`UeStatsCollector`/
  `BaseStationStatsCollector`) ganharam split real de GBR/non-GBR em
  2026-09-14 (§6.1), fechando o stub que confirmado em 2026-08-31 (§6.4)
  sempre retornava `-1`. O que continua fora de escopo é o encanamento
  final: `E2AgentApp`/`kpm_bridge` ainda só expõem `get_{dl,ul}_nongbr_*_ue()`
  via E2SM-KPM Style 2 — os novos getters GBR existem no C++, mas não têm
  campo `SIMU5G.*Gbr*` anunciado na RAN Function Description nem mensagem
  correspondente no `kpm_bridge`. É esse encanamento que falta pro dataset de
  treino de RRM via DRL conseguir ler GBR via RIC (hoje teria que ler direto
  do `LteMacEnbD2D::getDrbQosMap()`/scheduler, não via E2).
- **Múltiplas xApps concorrentes com arbitragem de política por UE** — o
  `E2AgentApp` já suporta múltiplas subscrições concorrentes (§4.5); RIC
  CONTROL não tem noção de "dono" por UE — duas xApps mandando políticas
  conflitantes pro mesmo UE, a última que chega simplesmente sobrescreve a
  anterior no mapa (`RrmPolicy`). Decisão do usuário em 2026-08-31: uma xApp
  só (`qos_scheduler_xapp`, §5.7/§6.4) por enquanto.
- Investigar a fundo (nível de código-fonte do RIC) a causa do atraso
  variável de entrega sob concorrência (§3.3) — caracterizado e contornável,
  não corrigido, porque é código de terceiro fora deste projeto.
- Política de decisão real/tunada pra `qos_scheduler_xapp` (§5.7/§6.4) — a
  atual é ilustrativa (prova o laço, não é RRM ajustado) e documentada como
  causa de um achado real de congestionamento sob carga agressiva.

Roteiro original (antes de CQI ter sido mapeado como possível): [2026-08-23-ue-throughput-qos-roadmap.md](fixes/2026-08-23-ue-throughput-qos-roadmap.md).
