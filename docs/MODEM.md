# MODEM.md — SS310AP (Shannon)

> **Estado atual:** o modem liga, lê o chip, registra na rede, informa operadora
> e sinal e conecta à internet móvel `[CONFIRMADO]` (2026-12-29). Recebe SMS
> em 2G e 3G `[CONFIRMADO]` (2026-12-30); em 4G ainda não se sabe. Não envia SMS nem faz
> ligações.

Marcação: `[CONFIRMADO]` aparece no log do kernel original deste modelo, no
device tree original ou no teste no aparelho; `[INFERIDO]` vem só do fonte da Samsung; `[HIPÓTESE]`
ainda precisa do aparelho.

## Peças

| Peça | Função |
|---|---|
| `modules/wisdom-modem/` | driver: verificação da assinatura pelo EL3, energia, mailbox, memória compartilhada |
| `overlays/modem.dtso` | endereços, interrupções e GPIOs, iguais aos do device tree original |
| `target/bin/wisdom-modem` | lê o firmware da partição `radio` e conduz a partida; faz o papel do `cbd` |
| `target/bin/wisdom-modemd` | atende o modem ligado e mostra chip, rede e sinal; com `--connect`, conecta à internet |
| `target/bin/wisdom-mobile`, `target/systemd/wisdom-mobile.service` | ligam tudo na ordem certa e conectam |
| `target/bin/wisdom-mobile-switch` | janela com o botão de ligar e desligar |
| `target/bin/wisdom-sms` | janela com as mensagens recebidas |
| `tests/modem_layout.c` | compara os anéis de memória com os que o kernel original registrou |
| `tests/test_modem_loader.py` | testa o carregador com uma imagem inventada e um driver simulado |
| `tests/test_modemd.py` | testa o `wisdom-modemd` com mensagens do log original, e os textos da janela |
| `tests/test_sms.py` | testa o recebimento e a leitura de SMS com mensagens inventadas |

Nada disso inicia sozinho no boot.

## Memória

Base `0xF5400000`, 120 MiB, já reservada no device tree. `[CONFIRMADO]`

| Deslocamento | Conteúdo | Origem |
|---|---|---|
| `0x0000000` | BOOT | partição `radio` |
| `0x0010000` | MAIN | partição `radio` |
| `0x6300000` | NV, 1 MiB: IMEI e calibração de rádio | `nv_data.bin`, partição `efs` |
| `0x6900000` | VSS | partição `radio` |
| `0x7000000` | região compartilhada, 8 MiB | montada pelo driver |

Os tamanhos são lidos do índice (`TOC`) no começo da partição `radio`.

## Sequência

1. O carregador pede a memória de volta ao EL3 e copia as quatro partes.
2. O EL3 confere a assinatura do BOOT e do MAIN. `[CONFIRMADO]`
3. O driver zera a mailbox, liga o modem (`CP_PWRON`, `CP_START`) e espera
   `0x0504` do PMU chegar a 5. `[CONFIRMADO]`
4. Conversa com o carregador interno do modem: `0x900D` → `0xA00D`,
   `0x9F00` → `0xAF00`, uma palavra de 32 bits por quadro. `[CONFIRMADO]`
5. O modem manda `INIT_START`; o driver descreve os 9 canais e responde
   `PIF_INIT_DONE`. `[CONFIRMADO]`
6. O modem manda `CP_START`. `[CONFIRMADO]`

O nível ativo das interrupções 19 e 217 é `[INFERIDO]`: o device tree original
não o informa.

7. Quando um programa abre `/dev/wisdom-modem-ipc0` e `/dev/wisdom-modem-rfs0`,
   o driver grava a tabela de clocks e a calibração ETDAC (fusível `0x1000902c`,
   lido pelo EL3) e manda `INIT_END`. O valor lido é o mesmo do log original.
   `[CONFIRMADO]`

## Mensagens

Cada leitura ou escrita nesses dispositivos é um quadro SIPC5 inteiro. No canal
235 vai o protocolo da Samsung, com cabeçalho de 7 bytes: tamanho (16 bits),
sequência, sequência respondida, grupo, índice e tipo. Tipos do lado do tablet:
1 executar, 2 perguntar, 3 ajustar. `[CONFIRMADO]` no log.

| Mensagem | Conteúdo |
|---|---|
| `05 01` | chip: `80` ausente, `00` pronto, `82` iniciado, `83` agenda lida |
| `01 07` | rádio: 1 desligado, 2 ligado; executar com `02 02` liga e com `01 00` desliga |
| `08 05` | registro: tecnologia, domínio (2 voz, 3 dados), estado |
| `08 03` | operadora, em ASCII a partir do 4º byte |
| `07 06` | sinal: dBm sem o sinal negativo, nível de 0 a 31 `[INFERIDO]` |
| `04 02` | SMS recebido: rede (2 = GSM), tipo, posição no chip, número, tamanho e o PDU com o endereço da central |
| `04 06` | resposta ao SMS: rede, resultado (0 = guardado, `80 80` = sem espaço), número e um zero; executar |
| `04 07`, `04 0c` | ajustar: o tablet aceita mensagens; há espaço (1) |
| `80 01` | confirmação; código `0x8000` é aceito |

No canal 245 o modem lê e grava o NV (`42 01` e `42 02` na `libsamsung-ipc`). Um
pedido maior que um quadro continua nos seguintes. O pedido `0x11`, de
abrir um arquivo, fica sem resposta. O modem gravou 139 KB em dois pedidos e
aceitou as respostas. `[CONFIRMADO]`

O `wisdom-modemd` aplica as gravações só numa cópia em memória, perdida no fim;
a partição `efs` nunca muda. Ele não mostra IMEI, número, dados do chip nem a
célula. Pare-o e o modem fica sem quem o atenda: chamadas que chegarem ao chip não
aparecem em lugar nenhum, e os SMS esperam na operadora, que os descarta depois
de um tempo.

## SMS

O formato de `04 02` e `04 06` vem da `libsamsung-ipc` e foi conferido no
`libsec-ril.so` deste modelo. `[CONFIRMADO]`

Com `--sms PASTA`, o `wisdom-modemd` grava cada mensagem no disco e só depois
responde à rede, porque a operadora apaga a mensagem confirmada. Se a gravação
falhar, ele responde que não há espaço e a operadora pode tentar de novo. Mensagem repetida
é confirmada sem ser gravada outra vez. O `04 07` do modem responde ao do tablet:
quem responder a cada um cria um laço sem fim.

As mensagens ficam em `/var/lib/wisdom/sms/messages.jsonl`, como vieram, legíveis
pelo root e pelo grupo `netdev`. Não há como apagá-las pela janela. O log só diz
que chegou uma mensagem, sem número nem texto. O aplicativo **Mensagens**
(`wisdom-sms`) mostra remetente, hora e texto, junta as partes das longas e
acompanha o que chega. Fotos (MMS) não funcionam. As mensagens só chegam com a
**Internet do chip** ligada, que é quem mantém o modem atendido.

Teste no aparelho em 2026-12-30, sem conexão de dados e com envios feitos só para
o teste, a um serviço gratuito da operadora. As respostas vinham em duas partes:

| Rede | Envio | Recebimento |
|---|---|---|
| 2G | aceito em 4 s, duas vezes | duas partes, guardadas e lidas inteiras `[CONFIRMADO]` |
| 3G, com registro de dados | falhou três vezes: `80 2a`, `80 2f` e `80 6f` | duas partes, guardadas e lidas inteiras `[CONFIRMADO]` |
| 3G, só com voz (`08 08` em 2) | aceito em 2 s, uma vez | sim |
| 4G | o modem não registrou em 30 s só com LTE | não testado |

Pela 3GPP TS 24.011 esses códigos são as causas 42 (congestionamento), 47
(recurso indisponível) e 111 (erro de protocolo). O envio só passou sem registro
de dados: o modem parece mandar o SMS pelo domínio de pacotes, e a rede não o
aceita ali `[HIPÓTESE]`. Isso só importa para um envio futuro. Falta testar o
recebimento em 4G e com a internet do chip em uso.

## Internet móvel

`wwan0` leva os pacotes da primeira conexão. São pacotes IP sem cabeçalho nos
anéis 7 e 8; a palavra de tamanho traz o canal (10) na metade alta.
`[CONFIRMADO]`

O `wisdom-modemd --connect APN` espera o registro de dados e manda `0d 14`
(perfil de LTE), `0d 01` (APN) e `0d 04` (ativar). A rede responde com `0d 09`,
que traz endereço e DNS. Ao terminar, ele desconecta. Fora da rede de origem só
conecta com `--roaming`. Só há IPv4.

Para que só um programa escolhido gaste os dados do chip, ponha a interface num
espaço de rede próprio antes de conectar:

```sh
ip netns add modem
ip link set wwan0 netns modem
/opt/wisdom/bin/wisdom-modemd --nv /mnt/nv_data.bin --connect APN --netns modem &
ip netns exec modem ping -c 4 1.1.1.1
```

### No desktop

O aplicativo **Internet do chip** (`wisdom-mobile-switch`) liga e desliga o
`wisdom-mobile.service`, que não inicia no boot. O serviço monta a `efs` só para
si, em modo de leitura, liga o modem se preciso e conecta. O APN fica em
`/etc/wisdom/mobile.conf`. O NetworkManager cuida do endereço e do DNS, com o
Wi-Fi sempre na frente. Desligar encerra a conexão e o rádio; o modem em si só
apaga com o reinício do tablet. Se a rede derrubar a conexão, o programa a refaz,
ver [Quando o sinal cai](#quando-o-sinal-cai).

### Medidas

Teste de 2026-12-29, em 3G e sem usuário nem senha, com o Wi-Fi desligado e a
CPU em carga variável: conexão em cerca de 11 s após ligar; ping de 37 a 53 ms;
25 MB recebidos a 5,5 Mbit/s e 3 MB enviados a 2,2 Mbit/s, sem perda na
interface. `[CONFIRMADO]` Uso por horas não foi medido. O gasto de bateria está
em [POWER.md](POWER.md#23-consumo-na-bateria).

### 4G

`08 0a` escolhe as redes por bits; `0b` inclui 2G, 3G e 4G e já vem assim, e
`08` é só 4G. A tecnologia `21` é LTE, pela tabela da `libsec-ril` original. O
`0d 14` vai antes do registro, como o LTE pede.

Em 2026-12-29 o modem conectou em 4G `[CONFIRMADO]`, com sinal fraco (nível 0 a
1) e ping de 38 a 64 ms. A velocidade em 4G não foi medida. Uma busca anterior
(`08 04`), no mesmo dia, não achou o 4G da operadora do chip; a cobertura ali é
fraca `[INFERIDO]`. No 4G o registro chega com o domínio 1, que vale para voz e
dados juntos.

### Quando o sinal cai

O `wisdom-modemd` refaz a conexão assim que a rede aceita dados de novo. Se a rede
recusa ou não responde em 45 s, ele espera 15 s e tenta outra vez, dobrando a
espera até 5 minutos.

Teste de 2026-12-29, com a queda provocada por comandos ao modem `[CONFIRMADO]`:

| Queda | Reconexão |
|---|---|
| rádio desligado por 27 s | 6,7 s depois de religado, em 3G |
| rede 4G reiniciada | cerca de 1 s |
| 4G para 3G | 7 a 9 s |
| 3G para 4G | 2 a 4 s |

Logo após conectar em 3G, os primeiros pacotes demoraram de 2 a 5 s; depois o ping
ficou entre 0,3 e 0,6 s, sem perda. A espera após recusa ou falta de resposta foi
testada só no PC, e a perda de sinal em movimento não foi testada.

A resposta `0d 09` traz, no 2º e no 3º byte, bits que dizem quais campos valem;
`0x2000` é o MTU. Não é um código de erro.

## O firmware de energia

O modem fala direto com o firmware de energia (ACPM), sem passar pelo Linux, e
chama o complemento de frequências dele (FVP, plugin 3). O kernel original carrega
esse complemento em todo boot; o nosso não carregava. Quando os dados começavam,
o firmware pulava para o endereço vazio `0x7800` e travava com um hard fault,
visto no registro dele. CPU e GPU ficavam sem trocar de clock, com o erro -108,
até o reinício. `[CONFIRMADO]`, em duas de duas tentativas.

O `wisdom-modem` agora carrega o complemento antes de ligar o modem e se recusa a
continuar sem ele. O arquivo é `exynos7885_acpm_fvp.fw`, ver
[FIRMWARE.md](FIRMWARE.md). Depois disso não houve falha em quatro partidas do
modem, com mais de 5000 trocas de clock numa delas. `[CONFIRMADO]` O complemento
decide sozinho, com as tabelas da Samsung, a frequência que o modem pede; se ele
muda a da memória durante o uso é `DESCONHECIDO`.

## Problemas abertos

- O pedido de arquivo `0x11` (abrir) não é respondido. O modem pede
  `CP_AUDIO_SLSI_OMC_AUDIODATA.bin`, que é o áudio das ligações.
- As mudanças do NV se perdem quando o serviço para.

## Cuidados

- `efs`, `cpefs` e `radio` nunca são gravadas. O NV tem o IMEI e a calibração
  individual: perdê-lo não tem conserto.
- Montar ext4 com `ro` ainda reproduz o journal, o que é uma gravação. Use
  `ro,noload`. O carregador recusa um NV que esteja numa montagem gravável.
- O NV é lido no próprio tablet. Não copie para o PC nem anexe a relatos.
- Depois de ligado, o modem só para com um reinício do tablet; o módulo não sai
  da memória.
- O driver não muda tensões nem limites de clock; o firmware de energia atende o
  modem com as tabelas da Samsung, como no sistema original.

## Teste no aparelho

Só com autorização do dono. O primeiro comando apenas lê o índice da `radio`:

```sh
/opt/wisdom/bin/wisdom-modem --check
```

A partida:

```sh
mount -o ro,noload /dev/disk/by-partlabel/efs /mnt
/opt/wisdom/bin/wisdom-load modem.dtbo
/opt/wisdom/bin/wisdom-load wisdom-modem
/opt/wisdom/bin/wisdom-modem --nv /mnt/nv_data.bin
/opt/wisdom/bin/wisdom-modemd --nv /mnt/nv_data.bin --seconds 60
umount /mnt
cat /sys/bus/platform/devices/12080000.modem/state
```

O esperado é `online`, e `CP_START, the modem runs` no `dmesg`.

Resultado do teste de 2026-12-29, com o Debian montado em `ro,noload` só para
ter o Python e toda a eMMC em somente leitura:

```
CP_CTRL 1: 0x000046a8 -> 0x000046aa (0)
CP_CTRL 0: 0x00000000 -> 0x00000008 (0)
board revision 5, loader status 0x2
INIT_START, answered PIF_INIT_DONE
CP_START, the modem runs
```

Da partida ao `CP_START` passaram cerca de 1,1 s. O módulo desse teste foi
compilado com o clang 19 do Android NDK, não com o compilador do projeto.

No mesmo dia, já no Debian e com um chip no tablet, o modem aceitou o chip em
cerca de 3 s e registrou voz e dados na rede da operadora em menos de um minuto e
meio, com sinal entre −87 e −94 dBm.

## Testes no PC

```sh
cc -o /tmp/t tests/modem_layout.c && /tmp/t
python3 tests/test_modem_loader.py
python3 tests/test_modemd.py
python3 tests/test_sms.py
```

## Próximas etapas

1. `CP_START` no aparelho: feito.
2. Estado do SIM, registro na rede e sinal, pelo canal 235: feito.
3. Dados móveis: conecta em 3G e 4G e reconecta sozinho.
4. SMS: recebe em 2G e 3G; falta confirmar em 4G, e enviar.
5. Voz, que depende do áudio.

A etapa 5 exige mais do substituto da RIL da Samsung que o `wisdom-modemd`
começa.
