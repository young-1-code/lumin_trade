import { useCallback, useState } from 'react';
import { useMutation, useQueryClient } from '@tanstack/react-query';
import {
  AutoComplete,
  Button,
  Form,
  Input,
  InputNumber,
  Select,
  Tabs,
  message,
} from 'antd';
import { useSearchParams } from 'react-router-dom';
import { api } from '../api';
import { ApiError } from '../api/client';
import { useBoot, usePositions, useT0Instances } from '../api/hooks';
import T0Drawer from '../features/t0/T0Drawer';
import T0Grid from '../features/t0/T0Grid';
import { describeError } from '../shared/errors';
import { allowedT0Actions } from '../features/parent-order/stateMachine';
import type {
  CreateT0Request,
  T0Action,
  T0Instance,
  T0Params,
} from '../shared/types';
import { useSessionStore } from '../stores/session';

const T0_ACTION_TEXT: Record<T0Action, string> = {
  start: '启动',
  pause: '暂停',
  resume: '继续',
  stop: '终止',
};
const BATCH_ACTIONS: T0Action[] = ['start', 'pause', 'resume', 'stop'];

interface CreateT0FormValues extends T0Params {
  positionCode?: string;
  code: string;
  baseQty: number;
}

function CreateT0Form({ onCreated }: { onCreated(): void }) {
  const [form] = Form.useForm<CreateT0FormValues>();
  const queryClient = useQueryClient();
  const { data: boot } = useBoot();
  const acctId = useSessionStore((state) => state.acctId);
  const accounts = useSessionStore((state) => state.accounts);
  const account = accounts.find((item) => item.acctId === acctId);
  const { data: positionsData } = usePositions(acctId);

  const create = useMutation({
    mutationFn: (input: CreateT0Request) => api.createT0(input),
    onSuccess: () => {
      message.success('T0 母单已创建');
      form.resetFields();
      void queryClient.invalidateQueries({ queryKey: ['t0'] });
      onCreated();
    },
    onError: (error) => {
      const described =
        error instanceof ApiError
          ? describeError(error.code, error.message)
          : { title: '系统异常', detail: '创建 T0 母单失败' };
      void message.error(`${described.title}：${described.detail}`);
    },
  });

  const submit = (values: CreateT0FormValues) => {
    if (!acctId) {
      void message.error('请先选择资金账号');
      return;
    }
    create.mutate({
      acctId,
      code: values.code,
      baseQty: values.baseQty,
      buySignalPpm: values.buySignalPpm,
      sellSignalPpm: values.sellSignalPpm,
      params: {
        buySignalPpm: values.buySignalPpm,
        sellSignalPpm: values.sellSignalPpm,
        qtyPerLevel: values.qtyPerLevel,
        maxDeviationQty: values.maxDeviationQty,
        bandStepPpm: values.bandStepPpm,
        bandLevels: values.bandLevels,
        confidenceLowPpm: values.confidenceLowPpm,
        confidenceHighPpm: values.confidenceHighPpm,
        signalStaleSeconds: values.signalStaleSeconds,
        panicMovePpm: values.panicMovePpm,
        forcedCloseAt: values.forcedCloseAt,
        signalSource: values.signalSource,
      },
    });
  };

  const positionOptions = (positionsData?.positions ?? [])
    .filter((position) => position.availableQty > 0)
    .map((position) => ({
      value: position.code,
      label: `${position.code} ${position.codeName} · 可用 ${position.availableQty.toLocaleString()}`,
      position,
    }));

  return (
    <Form<CreateT0FormValues>
      form={form}
      layout="vertical"
      className="algo-create t0-create"
      initialValues={{
        buySignalPpm: 1000,
        sellSignalPpm: 1000,
        qtyPerLevel: 100,
        maxDeviationQty: 1000,
        bandStepPpm: 10000,
        bandLevels: 3,
        confidenceLowPpm: 600000,
        confidenceHighPpm: 750000,
        signalStaleSeconds: 180,
        panicMovePpm: 20000,
        forcedCloseAt: '14:50',
        signalSource: 'builtin',
      }}
      onFinish={submit}
    >
      <div className="t0-create-account">
        当前资金账号：{account ? `${account.name} · ${account.acctId}` : '未选择'}
      </div>
      <Form.Item label="从持仓选择" name="positionCode">
        <Select
          allowClear
          placeholder={
            positionOptions.length > 0 ? '选择当前账号的持仓标的' : '当前账号暂无可用持仓'
          }
          disabled={positionOptions.length === 0}
          options={positionOptions}
          onChange={(code) => {
            const selected = positionOptions.find((option) => option.value === code)?.position;
            if (selected) {
              form.setFieldsValue({ code: selected.code, baseQty: selected.availableQty });
            }
          }}
        />
      </Form.Item>
      <Form.Item
        label="标的"
        name="code"
        rules={[{ required: true, message: '请选择标的' }]}
      >
        <AutoComplete
          options={(boot?.codes ?? []).map((item) => ({
            value: item.code,
            label: `${item.code} ${item.name}`,
          }))}
          filterOption={(input, option) =>
            String(option?.label ?? '').includes(input)
          }
          placeholder="代码 / 名称"
        />
      </Form.Item>
      <Form.Item
        label="底仓数量"
        name="baseQty"
        rules={[{ required: true, message: '请输入底仓数量' }]}
      >
        <InputNumber min={1} precision={0} style={{ width: '100%' }} />
      </Form.Item>
      <div className="t0-form-section-title">策略参数</div>
      <div className="form-row">
        <Form.Item
          label="单档下单量"
          name="qtyPerLevel"
          rules={[{ required: true, message: '请输入单档下单量' }]}
        >
          <InputNumber min={1} precision={0} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item
          label="日内敞口上限"
          name="maxDeviationQty"
          rules={[{ required: true, message: '请输入日内敞口上限' }]}
        >
          <InputNumber min={1} precision={0} style={{ width: '100%' }} />
        </Form.Item>
      </div>
      <div className="form-row">
        <Form.Item
          label="买入信号阈值（ppm）"
          name="buySignalPpm"
          rules={[{ required: true, message: '请输入买入阈值' }]}
        >
          <InputNumber min={0} precision={0} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item
          label="卖出信号阈值（ppm）"
          name="sellSignalPpm"
          rules={[{ required: true, message: '请输入卖出阈值' }]}
        >
          <InputNumber min={0} precision={0} style={{ width: '100%' }} />
        </Form.Item>
      </div>
      <div className="form-row">
        <Form.Item
          label="价格保护带（ppm）"
          name="bandStepPpm"
          rules={[{ required: true, message: '请输入价格保护带' }]}
        >
          <InputNumber min={1} max={1000000} precision={0} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item
          label="网格档位"
          name="bandLevels"
          rules={[{ required: true, message: '请输入网格档位' }]}
        >
          <InputNumber min={1} max={20} precision={0} style={{ width: '100%' }} />
        </Form.Item>
      </div>
      <div className="form-row">
        <Form.Item
          label="置信度下限（ppm）"
          name="confidenceLowPpm"
          rules={[{ required: true, message: '请输入置信度下限' }]}
        >
          <InputNumber min={0} max={1000000} precision={0} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item
          label="置信度高档线（ppm）"
          name="confidenceHighPpm"
          rules={[{ required: true, message: '请输入置信度高档线' }]}
        >
          <InputNumber min={0} max={1000000} precision={0} style={{ width: '100%' }} />
        </Form.Item>
      </div>
      <div className="form-row">
        <Form.Item
          label="信号有效期（秒）"
          name="signalStaleSeconds"
          rules={[{ required: true, message: '请输入信号有效期' }]}
        >
          <InputNumber min={1} precision={0} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item
          label="保护触发幅度（ppm）"
          name="panicMovePpm"
          rules={[{ required: true, message: '请输入保护触发幅度' }]}
        >
          <InputNumber min={0} max={1000000} precision={0} style={{ width: '100%' }} />
        </Form.Item>
      </div>
      <div className="form-row">
        <Form.Item
          label="强平时间"
          name="forcedCloseAt"
          rules={[
            { required: true, message: '请输入强平时间' },
            { pattern: /^([01]\d|2[0-3]):[0-5]\d$/, message: '格式应为 HH:mm' },
          ]}
        >
          <Input placeholder="14:50" />
        </Form.Item>
        <Form.Item label="信号源" name="signalSource">
          <Select
            options={[
              { value: 'builtin', label: '系统内置信号' },
              { value: 'ai', label: 'AI 外部信号' },
              { value: 'hybrid', label: '内置 + AI' },
            ]}
          />
        </Form.Item>
      </div>
      <Button type="primary" htmlType="submit" loading={create.isPending}>
        提交
      </Button>
    </Form>
  );
}

export default function T0Page() {
  const [searchParams, setSearchParams] = useSearchParams();
  const queryClient = useQueryClient();
  const { data: instances = [] } = useT0Instances();
  const [detailId, setDetailId] = useState<string | null>(null);
  const [selectedIds, setSelectedIds] = useState<string[]>([]);
  const [batchBusy, setBatchBusy] = useState(false);
  const tab = searchParams.get('tab') === 'create' ? 'create' : 'list';

  const actionMutation = useMutation({
    mutationFn: ({ instanceId, action }: { instanceId: string; action: T0Action }) =>
      api.instanceAction(instanceId, action),
    onSuccess: () => {
      void queryClient.invalidateQueries({ queryKey: ['t0'] });
    },
    onError: (error) => {
      const described =
        error instanceof ApiError
          ? describeError(error.code, error.message)
          : { title: '系统异常', detail: '操作失败' };
      void message.error(`${described.title}：${described.detail}`);
    },
  });

  const openDetail = useCallback(
    (instance: T0Instance) => setDetailId(instance.instanceId),
    [],
  );
  const selectedInstances = instances.filter((instance) =>
    selectedIds.includes(instance.instanceId),
  );
  const commonActions = BATCH_ACTIONS.filter(
    (action) =>
      selectedInstances.length > 0 &&
      selectedInstances.every((instance) => allowedT0Actions(instance.status).includes(action)),
  );

  const runBatchAction = async (action: T0Action) => {
    const targets = selectedInstances.filter((instance) =>
      allowedT0Actions(instance.status).includes(action),
    );
    if (targets.length === 0) {
      return;
    }
    setBatchBusy(true);
    const results = await Promise.allSettled(
      targets.map((instance) =>
        actionMutation.mutateAsync({ instanceId: instance.instanceId, action }),
      ),
    );
    setBatchBusy(false);
    const failed = results.filter((result) => result.status === 'rejected').length;
    if (failed > 0) {
      void message.warning(`${failed} 个 T0 实例操作失败，请刷新后重试`);
    }
  };

  return (
    <div className="page t0-page">
      <Tabs
        activeKey={tab}
        onChange={(key) => setSearchParams(key === 'list' ? {} : { tab: key })}
        items={[
          {
            key: 'list',
            label: 'T0 实例列表',
            children: (
              <>
                <div className="grid-toolbar">
                  <div className="grid-toolbar-summary">
                    <span className="muted">
                      共 {instances.length} 个 T0 实例
                      {selectedInstances.length > 0
                        ? ` · 已选 ${selectedInstances.length} 个`
                        : ''}
                    </span>
                    <span className="grid-toolbar-hint">点击蓝色实例号查看详情</span>
                    <span className="grid-toolbar-hint">勾选后批量操作</span>
                  </div>
                  <div className="toolbar-actions">
                    {BATCH_ACTIONS.map((action) => (
                      <Button
                        key={action}
                        size="small"
                        disabled={
                          selectedInstances.length === 0 ||
                          !commonActions.includes(action)
                        }
                        danger={action === 'stop'}
                        type={
                          action === 'start' || action === 'resume'
                            ? 'primary'
                            : 'default'
                        }
                        loading={batchBusy}
                        onClick={() => void runBatchAction(action)}
                      >
                        {selectedInstances.length > 1
                          ? `批量${T0_ACTION_TEXT[action]}`
                          : T0_ACTION_TEXT[action]}
                      </Button>
                    ))}
                    <span className="muted">强平截止 14:50</span>
                  </div>
                </div>
                <T0Grid
                  instances={instances}
                  onInstanceClick={openDetail}
                  onSelectionChanged={(rows) =>
                    setSelectedIds(rows.map((row) => row.instanceId))
                  }
                />
              </>
            ),
          },
          {
            key: 'create',
            label: '创建母单',
            children: <CreateT0Form onCreated={() => setSearchParams({})} />,
          },
        ]}
      />

      <T0Drawer
        instanceId={detailId}
        busy={actionMutation.isPending || batchBusy}
        onClose={() => setDetailId(null)}
        onAction={(instanceId, action) => actionMutation.mutate({ instanceId, action })}
      />
    </div>
  );
}
