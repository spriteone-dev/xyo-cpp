"""CC0-1.0. Original mini lexicon and optional MeCab/IPADIC input."""
import subprocess

WORDS = dict(pair.split(':') for pair in '''
こんにちは:こんにちわ こんばんは:こんばんわ 今日は:きょーわ 今日:きょー 明日:あした 昨日:きのー 今朝:けさ 今夜:こんや 今:いま 毎日:まいにち 毎朝:まいあさ 朝:あさ 昼:ひる 夜:よる 時間:じかん 午前:ごぜん 午後:ごご
月曜日:げつよーび 火曜日:かよーび 水曜日:すいよーび 木曜日:もくよーび 金曜日:きんよーび 土曜日:どよーび 日曜日:にちよーび 誕生日:たんじょーび
私は:わたしわ 私:わたし 僕は:ぼくわ 僕:ぼく 君は:きみわ 君:きみ 名前は:なまえわ 名前:なまえ 友達:ともだち 先生:せんせー 学生:がくせー 小学校:しょーがっこー 中学校:ちゅーがっこー 学校へ:がっこーえ 学校:がっこー 大学:だいがく 勉強:べんきょー 家:いえ 家族:かぞく
日本語:にほんご 日本:にほん 東京:とーきょー 大阪:おーさか 世界:せかい 宇宙:うちゅー 地球:ちきゅー 人間:にんげん 人:ひと
天気:てんき 晴れ:はれ 雨:あめ 雪:ゆき 曇り:くもり 空:そら 青い:あおい 赤い:あかい 白い:しろい 黒い:くろい 花:はな 山:やま 川:かわ 海:うみ 星:ほし 月:つき 太陽:たいよー 春:はる 夏:なつ 秋:あき 冬:ふゆ
猫:ねこ 犬:いぬ 鳥:とり 魚:さかな 水:みず ご飯:ごはん 食べ:たべ 飲み:のみ 行く:いく 行き:いき 行っ:いっ 帰り:かえり 帰る:かえる 見る:みる 見て:みて 見え:みえ 読み上げ:よみあげ 読み:よみ 読む:よむ 書く:かく 話す:はなす 話し:はなし 聞こえ:きこえ 聞い:きい 遊ぶ:あそぶ 遊び:あそび 作っ:つくっ 作り:つくり 作る:つくる
元気:げんき 大丈夫:だいじょーぶ 大好き:だいすき 好き:すき 楽しい:たのしい 楽しみ:たのしみ 嬉しい:うれしい 美味しい:おいしい 良い:よい 可愛い:かわいい 大きい:おおきい 小さい:ちいさい 面白い:おもしろい 初めまして:はじめまして 宜しく:よろしく 願い:ねがい 有難う:ありがとー
音声合成:おんせーごーせー 音声:おんせー 音楽:おんがく 音:おと 声:こえ 漢字:かんじ 文字:もじ 文章:ぶんしょー 言葉:ことば 変換:へんかん 入力:にゅーりょく 作品:さくひん 開始:かいし 終了:しゅーりょー 成功:せいこー 失敗:しっぱい 正解:せいかい 問題:もんだい 答え:こたえ 次:つぎ Scratch:すくらっち TTS:てぃーてぃーえす AI:えーあい
'''.split())


def analyze(text):
    raw=subprocess.run(['mecab'],input=text+'\n',encoding='utf8',capture_output=True,check=True).stdout
    result=[]
    for line in raw.splitlines():
        if line=='EOS': continue
        token,sep,features=line.partition('\t')
        data=features.split(',')
        if not sep or len(data) not in (7,9):
            raise ValueError('UTF-8 IPADIC with default MeCab output required')
        result.append(data[8] if len(data)==9 and data[8]!='*' else token)
    return ''.join(result)


def phrases(path,valid):
    # Store complete lines, not separate tokens: は and へ depend on context.
    lines={}
    for entry in path.read_text(encoding='utf-8-sig').splitlines():
        if not entry.strip(): continue
        text,manual,kana=entry.strip().partition('\t')
        if not manual: kana=analyze(text)
        missing=set(kana)-set(valid)-{'ー'}
        if missing or not kana:
            raise ValueError(f'{text}: unsupported {missing}; supply a tab and kana reading')
        print(text,'→',kana)
        lines[text]=kana
    return lines
