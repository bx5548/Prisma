<p align="center">
  <img src="fonte/Prisma.png" width="112" height="112" alt="Ícone do Prisma">
</p>

<h1 align="center">Prisma</h1>

<p align="center">
  Player de mídia para Windows com foco em Dolby Vision e áudio espacial.<br>
  <strong>0.9.15 · prévia para Windows 11 x64</strong>
</p>

Extraia a pasta inteira em um diretório novo. Feche a versão anterior e abra Prisma.exe. Prisma.UI.exe e Prisma.Engine.dll fazem parte do aplicativo. Mantenha as DLLs na mesma pasta, inclusive libmpv-2.dll. O pacote já inclui os decodificadores do FFmpeg dentro dessa biblioteca. A versão é portátil e sem assinatura digital.

## Catálogos e legendas

Em **Configurações → Legendas**, ajuste cor, tamanho, negrito, fundo, contorno e sombra. Com o HDR do Windows ativo, **Brilho HDR** ajusta o branco das legendas em todos os vídeos. O padrão é 400 nits, limitado pelo pico informado pela tela. A prévia é SDR. Confira a saída em **Mais → Diagnóstico** durante a reprodução. O Prisma salva o estilo para o próximo vídeo. Para desfazer os ajustes, escolha **Restaurar padrão**.

A página do título mostra o logotipo, a imagem de fundo, o tipo, o ano, a duração, os gêneros e a nota do IMDb quando disponíveis no catálogo. Se a arte faltar, o Prisma usa o título em texto e tenta o pôster como fundo.

Em **Explorar**, a faixa abaixo de cada capa mostra o IMDb em uma escala de 0 a 10, o Metascore do Metacritic em 100 pontos e a aprovação da crítica no Rotten Tomatoes. Os dois últimos aparecem em porcentagem. Passe o mouse sobre a nota para conferir a escala e a data do registro, quando disponível. Um traço indica que a nota está indisponível.

O Prisma consulta o [Wikidata](https://www.wikidata.org/wiki/Property:P444) pelos IDs IMDb da página e guarda os resultados em memória por uma hora. A consulta não inclui arquivos, links de reprodução ou termos de busca. A nota do IMDb pode vir do campo informado pelo catálogo. As avaliações podem estar desatualizadas em relação aos sites de origem.

O início mostra os vídeos vistos recentemente, os filmes populares e os lançamentos recentes. As duas listas de filmes usam o complemento TMDB em português do Brasil, com o Cinemeta como alternativa quando instalado. Em Explorar, escolha filmes ou séries, filtre por gênero, ano, idioma ou período nas listas compatíveis e use Mostrar mais para avançar. A busca por nome no TMDB abrange o tipo escolhido e ignora o filtro da lista.

Na primeira abertura, o Prisma adiciona o TMDB e o OpenSubtitles v3 sem apagar histórico, favoritos ou complementos existentes. Remova ou reinstale os serviços em Complementos. O catálogo oferece informações e imagens. A reprodução exige um arquivo local ou uma fonte compatível.

Abra o título, escolha o episódio quando necessário e selecione uma fonte ou Abrir arquivo local. No player, pressione **C** ou clique em **CC**. Escolha o idioma e a versão que corresponde ao seu vídeo. O menu também permite carregar uma legenda local, desativar a faixa ou ajustar o tempo em passos de meio segundo. Para arquivos e links abertos diretamente, informe o ID IMDb no menu, como `tt0133093` para filme ou `tt0944947:1:1` para série, temporada e episódio.

O catálogo usa o [complemento TMDB hospedado pela ElfHosted](https://tmdb.elfhosted.com/pt-BR/manifest.json). O Prisma usa dados do TMDB e não é endossado ou certificado pelo TMDB. Ao abrir Legendas com o serviço ativo e um ID válido, o Prisma consulta o [OpenSubtitles v3](https://opensubtitles-v3.strem.io/manifest.json) com esse identificador. O vídeo e seu caminho local não são enviados. A legenda selecionada é carregada na memória. A disponibilidade das traduções e a sincronização dependem da versão do vídeo.

## Áudio Dolby e DTS

O menu e o diagnóstico numeram as faixas de áudio a partir de 1, sem contar vídeo nem legendas. Em MKV, o player usa o identificador da faixa para distinguir áudios do mesmo idioma e codec. Quando há uma única faixa, o Prisma a ativa automaticamente e mantém a seleção ao navegar pela linha do tempo.

Ao abrir um filme pela rede ou mudar de posição, o Prisma pode mostrar **Carregando áudio…**. A reprodução continua assim que o leitor de áudio estiver pronto. Se você já tinha pausado o filme, ele permanece pausado. Para validar conexões HTTPS, o libmpv usa uma cópia temporária dos certificados públicos de confiança do Windows. O Prisma remove essa cópia ao fechar a sessão.

Pressione **A** para conferir a faixa, a saída e o modo em uso. Em **Mais → Saída de áudio**, escolha a saída HDMI da TV ou soundbar, ou deixe **Automática** para seguir a saída multimídia padrão. O Prisma mantém a saída e o modo escolhidos ao abrir outros vídeos enquanto o aplicativo estiver aberto.

- **Automático (HDMI, espacial ou PCM)** usa passthrough em uma saída de vídeo digital compatível com o formato, com o Prisma a 100% e velocidade 1×. Em saídas sem vídeo com áudio espacial ativo, tenta reproduzir TrueHD e Dolby Digital Plus com objetos a 1× pelo Media Foundation. Para Dolby Digital (AC-3), envia os canais originais ao renderizador espacial a 1×. Uma faixa 5.1 aparece como **Espacial Windows · Dolby Digital (AC-3) · 5.1**. O AC-3 não contém objetos Atmos. Se a saída espacial estiver indisponível, tenta PCM. Comece com o volume baixo na soundbar. O volume do Windows pode não controlar o áudio em modo exclusivo.
- **Fones · Dolby Atmos (Windows)** usa o renderizador espacial selecionado no Windows. Para o JBL Quantum 650, escolha a saída Game e ative Dolby Atmos for Headphones no Windows. A 1×, com vídeo pelo Media Foundation e uma faixa Dolby Digital Plus compatível, pressione **A** e procure **objetos espaciais**. Em Diagnóstico, **Float_SpatialObjects** confirma que o renderizador recebe áudio decodificado com objetos. Se aparecer PCM ou apenas canais, a preservação dos objetos não foi confirmada. TrueHD usa o decodificador próprio do Prisma. O modo de vídeo libmpv usa PCM para fones.
- **PCM multicanal (libmpv)** decodifica no computador e negocia os canais com o Windows. Em **Mais → Diagnóstico**, confira a disposição dos canais antes e depois da conversão.
- **PCM estéreo (libmpv)** solicita uma mixagem de dois canais para aumentar a compatibilidade. O Windows pode continuar usando um dispositivo multicanal.
- **Preferir passthrough HDMI** pede a entrega de AC-3, E-AC-3, TrueHD, DTS ou DTS-HD à saída selecionada. Para Atmos e DTS:X, a faixa original e todo o caminho até o receptor precisam oferecer suporte. Use **100% no Prisma e velocidade 1×**. Comece com o volume do receptor baixo. Reduzir o volume do player ou mudar a velocidade seleciona PCM.
- **Áudio espacial do Windows** mantém disponível o renderizador ISpatialAudioClient da versão anterior. A apresentação de objetos TrueHD usa o decodificador experimental em Rust. Quando necessário, o player tenta as mixagens multicanal e estéreo. Outros codecs dependem do decodificador do Windows nessa opção.

**Como conferir o Atmos** — Pressione **A**. A marca na faixa identifica a origem. Se o modo indicar PCM, o áudio foi decodificado no computador e os objetos originais não seguem no PCM. Com passthrough, confira em **Mais → Diagnóstico** o formato comprimido informado pelo libmpv e confirme a indicação Atmos no painel da soundbar. O formato do transporte e a frequência do dispositivo não comprovam o que o receptor decodificou.

Em arquivos MKV reconhecidos pelo leitor, o Prisma separa as faixas de áudio antes de iniciar o vídeo. Isso evita a disputa pelo HDMI entre o Media Foundation e o libmpv. O vídeo controla a pausa, a posição e a velocidade do áudio.

Em MKVs por HTTPS com suporte a intervalos de bytes, o Prisma consulta o índice diretamente e compartilha os trechos lidos em memória entre o áudio e o vídeo. Ao abrir a mesma fonte por Explorar ou Recentes, o modo de compatibilidade do libmpv também usa os metadados do MKV e as preferências de saída HDMI. Na ausência de uma única faixa marcada como padrão, o Prisma começa pela primeira faixa de áudio. Links de uso único, servidores que limitam conexões e arquivos sem índice podem prejudicar a reprodução ou a busca.

Se a saída exclusiva falhar, o player desativa o passthrough e tenta PCM compartilhado. Se o Windows retornar C00D4E85, o Prisma libera a sessão e tenta retomar a posição anterior uma vez. Se a saída continuar ocupada, confira os aplicativos que usam áudio exclusivo. Antes de uma escolha manual, o Prisma pode tentar outra faixa, dando preferência ao mesmo idioma. Depois que você escolhe uma faixa, o Prisma tenta outros modos de reprodução para essa mesma faixa. Se nenhum funcionar, mantém a seleção e avisa no menu de áudio.

## Teste de Dolby Vision

Com **Priorizar Dolby Vision**, ao abrir um vídeo híbrido 8.1 ou perfil 7 com compatibilidade 6, o Prisma consulta a tela da janela. Se ela anunciar HDR10 sem Dolby Vision, o player solicita a camada HDR10. Confira **Base HDR10 solicitada** em Mais → Diagnóstico e confirme o sinal na própria tela. Deixe **Usar HDR** ligado no Windows para essa tela. Ao trocar de monitor, reabra o vídeo. Se a leitura da tela falhar, o Prisma mantém a prioridade Dolby Vision. O perfil 5 não tem base HDR10.

1. Em Complementos → Reprodução, deixe **Priorizar Dolby Vision**. Esse é o padrão. Abra primeiro o arquivo que já aciona o banner no monitor.
2. Abra um filme híbrido Dolby Vision 8.1 e HDR10. Em Mais → Diagnóstico, confira as dimensões do vídeo e os campos Configuração DV, Amostra HEVC e Descritor MF.
3. **dvhe.08 · NAL 62 solicitado** indica que o Prisma releu o perfil e as instruções de encaminhamento no descritor da fonte. O Windows ainda pode selecionar outra saída. Verifique o monitor. A assinatura da amostra é uma verificação parcial. Uma amostra inconclusiva não descarta o perfil registrado no cabeçalho.
4. Para comparar o mesmo arquivo, use Mais → Reabrir em modo automático. O aplicativo tenta manter a posição. Se o modo preferencial falhar, há uma tentativa automática de abrir o endereço original sem atribuir perfil. Uma mensagem indica quando isso ocorre. A reprodução pode usar a base HDR10 se a mídia e o sistema permitirem.
5. Use Mais → Copiar diagnóstico para registrar as informações técnicas. Não inclui o endereço do filme. Nenhum relatório é enviado automaticamente.

## Como funciona

A interface WebView2 cuida do catálogo. O motor C++ usa IMFMediaEngineEx, Direct3D 11 e DirectComposition em uma janela interna. A thread de reprodução é separada da interface. A extensão IMFMediaEngineExtension entrega a fonte do Media Foundation ao motor. O vídeo permanece no Media Foundation. O libmpv integrado abre somente o áudio e utiliza os decodificadores FFmpeg da biblioteca.

O modo preferencial verifica trechos limitados de uma fonte que permite acesso aleatório. Procura registros dvcC e dvvC no primeiro MiB de moov do MP4 ou no início do MKV (256 KiB). Uma busca inicial por uma assinatura de RPU é informativa. Não há validação de todos os quadros. Os nomes de fontes do complemento servem para ordenar resultados, nunca para criar metadados.

Para **uma única faixa de vídeo HEVC** com perfil 8.1 ou 5, camada base, indicação de RPU e sem camada de melhoria, o Prisma tenta configurar MF_MT_VIDEO_RENDERER_EXTENSION_PROFILE, MF_MT_FORWARD_CUSTOM_NALU e MF_DECODER_FWD_CUSTOM_SEI_DECODE_ORDER. Quando há várias faixas de vídeo, o Prisma evita aplicar um único registro global a todas e procura um perfil já exposto pelo Windows. Use Mais → Faixa de vídeo para trocar manualmente. Em uma faixa HEVC única de perfil 7 com compatibilidade 6, camada base, camada de melhoria e RPU declaradas, com Priorizar Dolby Vision, o Prisma converte os metadados RPU para 8.1 em tempo real e solicita dvhe.08 quando a tela não foi identificada como exclusiva para HDR10. A camada base permanece intacta. A camada de melhoria é descartada na reprodução, inclusive a contribuição visual da FEL. Mais → Diagnóstico mostra a contagem de RPU convertidas. O descritor confirma o pedido ao Windows. Confira a ativação no indicador da tela.

O arquivo original permanece intacto. O início depende da rede, da leitura dos cabeçalhos e do decodificador. Servidores sem busca por intervalo, URLs de uso único, arquivos com índices distantes ou metadados fora dos limites de leitura podem exigir o modo automático. Não há reconstrução de camada FEL, criação de Dolby Vision a partir de HDR10 ou garantia de passthrough de áudio. O modo automático não identifica se a tela recorreu silenciosamente a HDR10.

## Controles

A janela, o catálogo, os controles do player e as legendas acompanham a escala do Windows em cada tela. Para aumentar a interface na TV, selecione a TV em **Configurações → Sistema → Tela → Escala**. A imagem do vídeo continua usando a área de reprodução em pixels físicos.

A barra de título acompanha o modo claro ou escuro escolhido para os aplicativos no Windows, inclusive quando o tema muda com o Prisma aberto.

- Espaço pausa ou retoma. Setas saltam 10 segundos em fontes com busca. A barra permite avançar ou retroceder.
- F11 ou o botão de tela cheia alternam o modo em toda a aplicação. A tecla F também funciona fora dos campos de edição. No player, você também pode dar um duplo clique no vídeo.
- Para voltar ao catálogo mantendo a tela cheia, clique na seta Voltar do player. Esc sai da tela cheia e restaura a janela anterior. No player em janela, Esc volta às fontes.
- Voltar preserva a lista de fontes, o filtro e a rolagem. Ao iniciar pelo histórico, o Prisma consulta novamente o título e recupera o episódio salvo. Arquivos sem título associado retornam à área de origem.
- A abre as faixas de áudio. M alterna o som e as setas para cima e para baixo ajustam o volume. O botão 1× muda a velocidade. Em Mais, escolha a saída de áudio, edite os favoritos ou abra o diagnóstico.
- A barra semitransparente e o cursor somem após 3 segundos sem interação, inclusive em pausa, em janela ou em tela cheia. Mova o mouse ou use um atalho para exibi-los novamente. O menu aberto e os controles em uso permanecem visíveis. A barra mostra a estimativa de término quando há duração conhecida. C abre as legendas online e locais em SRT ou WebVTT UTF-8.
- O Prisma solicita 10 segundos de buffer às fontes de rede compatíveis. Ao trocar de faixa pela rede, ele reaproveita a conexão quando possível e aguarda a nova faixa ficar pronta por até 20 segundos. Para arquivos locais, a espera é de cerca de 5 segundos. Pressione Espaço para retomar antes do fim da espera. Se o vídeo já estava pausado, a troca mantém a pausa.
- O histórico salva periodicamente a posição. Alguns servidores entregam um MKV grande em sequência antes de permitir o acesso a outros pontos do filme. Nesse período, a troca de faixa continua disponível. Ao usar a linha do tempo, o Prisma verifica se o servidor já aceita a busca. Se a barra avisar que a fonte ainda não permite navegar, tente novamente mais tarde ou escolha outra fonte.

## Requisitos e dados

Use Windows 11 x64 com .NET Framework 4.8, WebView2 Runtime, Media Foundation e GPU compatível com Direct3D 11. HEVC e Dolby Vision dependem das extensões instaladas, licença do dispositivo, tela e driver. Para edições N, verifique o Media Feature Pack. Os formatos sem decodificador disponível podem falhar ou ficar sem som.

O serviço local usa 127.0.0.1. O catálogo consulta serviços externos. A pasta %APPDATA%\PrismaCinema da versão anterior continua em uso. Links com tokens e caminhos podem ficar em texto simples. Não compartilhe a configuração. O pacote não contém credenciais. Use endereços HTTPS diretos de fontes autorizadas. Não há mecanismo de torrent, DRM ou autenticação personalizada de provedores.

## Desenvolvimento e verificação

O código está na pasta fonte. Para recompilar use o SDK .NET 8, Go 1.24.3 ou superior e LLVM-MinGW UCRT x64 com x86_64-w64-mingw32-clang++ no PATH. Instale também Rust estável com Cargo e adicione o destino com `rustup target add x86_64-pc-windows-gnullvm`. Para o host MSVC, instale as ferramentas de compilação C++ do Visual Studio. Execute build.cmd com acesso ao NuGet e ao crates.io. O script compila o motor, os testes, a interface e o servidor local. As licenças das dependências estão em Licencas.

Os testes na saída HDMI Samsung incluíram PCM, AAC, AC-3, E-AC-3, TrueHD e DTS. O medidor da sessão do Windows registrou sinal nas duas demonstrações Atmos 5.1.2, com TrueHD e com DD+, reproduzidas em PCM. Em trechos silenciosos das mesmas faixas, o libmpv confirmou a negociação de spdif-truehd e spdif-eac3 por WASAPI exclusivo. O painel e o som físico da soundbar não foram verificados. DTS-HD MA e DTS:X ainda precisam de validação física com conteúdo compatível.

Referências técnicas

- https://mpv.io/manual/stable/#audio
- https://github.com/mpv-player/mpv/blob/5921fe50b/include/mpv/client.h
- https://github.com/Stremio/stremio-shell-ng/blob/main/src/stremio_app/stremio_player/player.rs
- https://github.com/NuvioMedia/NuvioDesktop/blob/Dev/composeApp/src/desktopMain/native/windows/player_bridge.cpp

- https://learn.microsoft.com/windows/win32/api/spatialaudioclient/nn-spatialaudioclient-ispatialaudioclient
- https://crates.io/crates/truehd
- https://crates.io/crates/oamd

- https://learn.microsoft.com/windows/win32/coreaudio/representing-formats-for-iec-61937-transmissions
- https://learn.microsoft.com/windows/win32/medfound/dolby-audio-decoder

- https://learn.microsoft.com/windows/win32/api/mfmediaengine/nn-mfmediaengine-imfmediaengineextension
- https://learn.microsoft.com/windows/win32/api/mfmediaengine/nf-mfmediaengine-imfmediaengineex-enablewindowlessswapchainmode
- https://learn.microsoft.com/windows/win32/medfound/mf-mt-video-renderer-extension-profile

## Controle Xbox na TV

Conecte o controle ao PC e deixe a janela do Prisma ativa. Pressione o direcional para destacar um item. Use o direcional ou o analógico esquerdo para navegar, A para confirmar e B para voltar. View (dois quadrados) alterna a tela cheia.

LB e RB mudam de aba. Menu (☰) leva à barra superior. Em Explorar, Y abre a busca. Nos campos de texto, A abre o teclado na tela, X apaga e Menu confirma. Para URLs complexas, use o teclado físico. As janelas de arquivo do Windows podem exigir mouse ou teclado.

Durante o vídeo, A pausa ou retoma, B fecha o vídeo, esquerda e direita saltam 10 segundos, LB e RB saltam um minuto e cima e baixo ajustam o volume. X abre legendas, Y abre áudio e Menu abre Mais. Nos menus, use cima e baixo para destacar opções, A para escolher e B para fechar.
