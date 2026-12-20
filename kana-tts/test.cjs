// CC0-1.0. Run with the repo's Scratch VM (interpreter).
const fs = require('fs');
const assert = require('assert').strict;
const VM = require('../refs/scratch-vm/src/index.js');
const Storage = require('../refs/scratch-vm/node_modules/scratch-storage');
const vm = new VM();
const rt = vm.runtime;
vm.attachStorage(new Storage());
vm.setCompilerOptions({enabled:false});
const examples = [
    ['', 'こんにちわ、かなぽっどです。'], ['ーキュート！','きゅうと。'],
    ['きゃっきゃ、しゃしゅしょ','きゃっきゃ、しゃしゅしょ'], ['abc漢字','かんじ'],
    ['今日は学校へ行きます。','きょおわがっこおえいきます。'],
    ['明日は図書館で本を読みます。','あしたわとしょかんでほんおよみます。'],
    ['庭には二羽の鶏がいます。','にわにわにわのにわとりがいます。'],
    ['私は日本語が大好きです','わたしわにほんごがだいすきです'],
    ['Scratchで音声合成','すくらっちでおんせえごおせえ'],
    ['ディスコ フォーク','でぃすこ、ふぉおく'], ['あーー','あああ'], ['お','お']
];
(async () => {
    await vm.loadProject(fs.readFileSync(__dirname+'/KanaPod.sb3'));
    await vm.addSprite(fs.readFileSync(__dirname+'/KanaPod.sprite3'));
    assert.equal(rt.targets.length,3);
    vm.deleteSprite(rt.targets[2].id);
    const sounds = new Set(rt.targets[1].sprite.sounds.map(s=>s.name));
    let asked=false, log=[];
    rt.on('QUESTION',q=>{if(q!==null) asked=true;});
    rt._primitives.sound_playuntildone = ({SOUND_MENU})=>{
        assert(sounds.has(SOUND_MENU),SOUND_MENU);
        log.push(SOUND_MENU);
    };
    async function next(){
        for(let i=0;i<500 && !asked;i++){
            rt._step();
            await new Promise(resolve=>setImmediate(resolve));
        }
        assert(asked,'missing input prompt');
        asked=false;
    }
    vm.greenFlag();
    await next();
    for(const [input,expected] of examples){
        log=[];
        rt.emit('ANSWER',input);
        await next();
        assert.equal(log.join(''),expected);
        console.log(input,log);
    }
    vm.stopAll();
    process.exit(0);
})().catch(e=>{console.error(e);process.exit(1);});
