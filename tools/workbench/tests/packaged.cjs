const {_electron:electron}=require('playwright');
const path=require('node:path');
const fs=require('node:fs');
const assert=require('node:assert/strict');
async function main(){
  const root=path.join(__dirname,'..');
  const env={...process.env,WORKBENCH_PYTHON:'this-python-does-not-exist.exe'};
  delete env.ELECTRON_RUN_AS_NODE;delete env.WORKBENCH_DEV_URL;
  const release=process.argv[2] ? path.resolve(process.argv[2]) : path.join(root,'release');
  const internal=path.join(release,'win-unpacked/resources/device-backend/_internal');
  for (const rel of [
    'pyocd/debug/sequences/sequences.lark',
    'pyocd/debug/sequences/default_sequences.yaml',
    'pyocd/debug/svd/svd_data.zip',
    'lark/grammars/common.lark',
  ]) {
    assert.equal(fs.existsSync(path.join(internal, rel)), true, `Missing bundled runtime data: ${rel}`);
  }
  const app=await electron.launch({executablePath:path.join(release,'win-unpacked/NebulizerStudio.exe'),args:[],env,timeout:30000});
  try{
    const page=await app.firstWindow();
    await page.waitForFunction(()=>document.querySelector('.sidebar-footer .badge')?.textContent==='就绪',{},{timeout:30000});
    assert.equal(await app.evaluate(({app})=>app.isPackaged),true);
    const status=await page.evaluate(()=>window.workbench.request('status'));assert.equal(status.connected,false);
    const ports=await page.evaluate(()=>window.workbench.request('ports'));assert.ok(Array.isArray(ports));
    const image=path.resolve(root,'../../build/upgrade-release/nebulizer_factory.hex');
    const result=await page.evaluate(p=>window.workbench.request('inspect-factory',{path:p}),image);assert.equal(result.length,131072);
    await page.getByTestId('nav-factory').click();await page.getByRole('heading',{name:'工厂 HEX 烧录'}).waitFor();
    assert.equal(await page.getByRole('checkbox',{name:/烧录校验成功后复位/}).isChecked(),true);
    assert.equal(await page.getByRole('checkbox').count(),1);
    await page.getByRole('button',{name:'使用随包固件'}).click();
    await page.getByRole('button',{name:'检查镜像'}).click();
    await page.getByText('镜像格式与完整性检查通过').waitFor();
    await page.screenshot({path:path.join(root,'test-results/packaged-factory.png'),fullPage:true});
    await page.getByTestId('nav-mist').click();
    await page.getByRole('heading',{name:'雾化板固件烧录'}).waitFor();
    assert.equal(await page.getByRole('button',{name:'连接设备'}).count(),0);
    assert.equal(await page.getByRole('button',{name:'选择 ELF'}).count(),0);
    assert.equal(await page.getByRole('button',{name:'刷新探针'}).count(),1);
    await page.getByRole('button',{name:'使用随包固件'}).click();
    await page.getByRole('button',{name:'检查镜像'}).click();
    await page.getByText('镜像格式与完整性检查通过').waitFor();
    assert.equal(await page.getByRole('button',{name:'烧录雾化板'}).isDisabled(),true);
    await assert.rejects(page.evaluate(p=>window.workbench.request('inspect-mist',{path:p}),image));
    await page.screenshot({path:path.join(root,'test-results/packaged-mist.png'),fullPage:true});
    console.log('PASS: packaged Electron, bundled no-Qt backend, ports and factory validation; external Python disabled');
  }finally{await app.close()}
}
main().catch(e=>{console.error(e);process.exitCode=1});
