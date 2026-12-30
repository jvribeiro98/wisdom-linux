# MODEM.md — SS310AP (Shannon)

> **Estado atual:** o modem liga e responde `CP_START` no aparelho
> `[CONFIRMADO]` (2026-12-29, um teste, pelo console do initramfs). Ainda não há
> sinal, dados, SMS nem voz.

Marcação: `[CONFIRMADO]` aparece no log do kernel original deste modelo, no
device tree original ou no teste no aparelho; `[INFERIDO]` vem só do fonte da Samsung; `[HIPÓTESE]`
ainda precisa do aparelho.

## Peças

| Peça | Função |
|---|---|
| `modules/wisdom-modem/` | driver: verificação da assinatura pelo EL3, energia, mailbox, memória compartilhada |
| `overlays/modem.dtso` | endereços, interrupções e GPIOs, iguais aos do device tree original |
| `target/bin/wisdom-modem` | lê o firmware da partição `radio` e conduz a partida; faz o papel do `cbd` |
| `tests/modem_layout.c` | compara os anéis de memória com os que o kernel original registrou |
| `tests/test_modem_loader.py` | testa o carregador com uma imagem inventada e um driver simulado |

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

O driver para no passo 6. `INIT_END` só deve ser enviado quando houver um
programa atendendo os canais de RIL e de arquivos.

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

## Testes no PC

```sh
cc -o /tmp/t tests/modem_layout.c && /tmp/t
python3 tests/test_modem_loader.py
```

## Próximas etapas

1. `CP_START` no aparelho: feito.
2. Estado do SIM, registro na rede e sinal, pelos canais 235 e 236.
3. Dados móveis, pelos canais 10 e 11.
4. SMS e, por último, voz, que depende do áudio.

As etapas 2 a 4 exigem um substituto livre para a RIL da Samsung. Não há um
confirmado para este modem.
