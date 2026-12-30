# MODEM.md — SS310AP (Shannon)

> **Estado atual:** o modem liga, lê o chip, registra na rede, informa operadora
> e sinal e conecta à internet móvel `[CONFIRMADO]` (2026-12-29). Ainda não há SMS
> nem ligações. Há um problema aberto com a energia, ver
> [Problemas abertos](#problemas-abertos): não deixe ligado no uso diário.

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
| `tests/modem_layout.c` | compara os anéis de memória com os que o kernel original registrou |
| `tests/test_modem_loader.py` | testa o carregador com uma imagem inventada e um driver simulado |
| `tests/test_modemd.py` | testa o `wisdom-modemd` com mensagens do log original |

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
| `01 07` | rádio: 1 desligado, 2 ligado |
| `08 05` | registro: tecnologia, domínio (2 voz, 3 dados), estado |
| `08 03` | operadora, em ASCII a partir do 4º byte |
| `07 06` | sinal: dBm sem o sinal negativo, nível de 0 a 31 `[INFERIDO]` |
| `80 01` | confirmação; código `0x8000` é aceito |

No canal 245 o modem lê e grava o NV (`42 01` e `42 02` na `libsamsung-ipc`). Um
pedido maior que um quadro continua nos seguintes. O pedido `0x11` é
`DESCONHECIDO` e fica sem resposta. O modem gravou 139 KB em dois pedidos e
aceitou as respostas. `[CONFIRMADO]`

O `wisdom-modemd` aplica as gravações só numa cópia em memória, perdida no fim;
a partição `efs` nunca muda. Ele não mostra IMEI, número, dados do chip nem a
célula. Pare-o e o modem fica sem quem o atenda: chamadas e SMS que chegarem ao
chip não aparecem em lugar nenhum.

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

Teste de 2026-12-29, em 3G e sem usuário nem senha: conectou 3 s após o pedido;
ping de 47 a 73 ms sem perda; HTTP e HTTPS com resposta 200. Gastou cerca de
14 KB. Velocidade, LTE e uso prolongado não foram medidos.

## Problemas abertos

- **O controle de energia parou uma vez.** Cerca de 8 s após o `INIT_END`, na hora
  em que os dados começaram, um pedido ao ACPM não teve resposta (`Timeout! ch:2`).
  O driver do ACPM então recusa os pedidos seguintes (erro -108), e CPU e GPU
  ficam sem trocar de clock até o tablet reiniciar. `[CONFIRMADO]` Não ocorreu nas
  13 inicializações anteriores do registro do sistema, 12 sem modem e uma com o
  modem sem dados. A ligação com o modem é `[INFERIDO]` de um só caso; a causa é
  `DESCONHECIDO`. Uma `[HIPÓTESE]`: o modem pede clocks de memória e de barramento
  pela mailbox, e o driver ainda não os atende.
- Com o freio térmico por clock também parado nesse estado, reinicie o tablet se
  o erro aparecer.
- O pedido de arquivo `0x11` não é respondido.

## Cuidados

- `efs`, `cpefs` e `radio` nunca são gravadas. O NV tem o IMEI e a calibração
  individual: perdê-lo não tem conserto.
- Montar ext4 com `ro` ainda reproduz o journal, o que é uma gravação. Use
  `ro,noload`. O carregador recusa um NV que esteja numa montagem gravável.
- O NV é lido no próprio tablet. Não copie para o PC nem anexe a relatos.
- Depois de ligado, o modem só para com um reinício do tablet; o módulo não sai
  da memória.
- O driver não muda tensões nem limites de clock.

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
```

## Próximas etapas

1. `CP_START` no aparelho: feito.
2. Estado do SIM, registro na rede e sinal, pelo canal 235: feito.
3. Dados móveis: conecta; falta resolver o problema de energia.
4. SMS e, por último, voz, que depende do áudio.

A etapa 4 exige mais do substituto da RIL da Samsung que o `wisdom-modemd`
começa.
